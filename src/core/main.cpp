#include <emscripten.h>
#include <emscripten/html5.h>
#include <GLES3/gl3.h>
#include <algorithm>
#include <cstdio>
#include <cmath>
#include <string>
#include <vector>
#include <queue>
#include <array>

#include "../math/vecmath.h"
#include "../math/noise.h"
#include "../graphics/renderer2d.h"
#include "../graphics/plume.h"
#include "../world/planet.h"
#include "../world/system_gen.h"
#include "../world/galaxy.h"
#include "../world/nearfield.h"
#include "../world/cavefield.h"
#include "../world/deposits.h"
#include "../world/outposts.h"
#include "../world/infestation.h"
#include "../world/rooms.h"
#include "trade.h"
#include "items.h"
#include "../entities/lander.h"
#include "../entities/cow.h"
#include "../entities/astronaut.h"
#include "../entities/crawler.h"
#include "../entities/bat.h"
#include "../entities/serpent.h"
#include "../entities/fish.h"
#include "../input/input.h"
#include "debug.h"
#include "../graphics/shader.h"

// ============================================================================
// Fullscreen atmosphere + cloud shader passes, ported from the original game's
// atmosphere.js / clouds.js. Each runs after the 2D scene and reconstructs the
// world point under every pixel from the camera transform, then shades a
// per-planet slab: the atmosphere is a thin Gaussian "arc/ring" band lit by the
// sun (blue Rayleigh on the day side, warm Mie at the terminator); the clouds
// are an FBM density field in a low-altitude band with Beer's-law opacity and
// sun-direction shading. Up to SHADER_MAX_PLANETS bodies.
// ============================================================================
static constexpr int SHADER_MAX_PLANETS = 10;

// Day -> dusk -> night, shared by the body and cloud shaders (and mirrored on
// the CPU by groundLight() below for everything drawn through Renderer2D).
//
// The light on the ground is a smooth function of the sun's elevation there
// (s = sine of the elevation: 1 overhead, 0 on the horizon, negative below):
//   - direct sunlight, eased in over the twilight width and colored by how
//     much air it has crossed — white through the day, gold, then orange-red
//     as the sun reaches the horizon (the same extinction that tints the sky);
//   - a twilight ambient that takes over as the sun goes under: sky-scattered
//     afterglow, rose on a blue-sky world, whatever the planet's air makes it
//     elsewhere;
//   - a dim night ambient in the sky's own tint.
// So the terminator is a long graded sweep — golden hour, dusk, blue hour —
// not a line. Airless worlds get a narrow width, white light and no twilight:
// a hard edge, as it should be with no air to scatter anything.
#define LIGHT_GLSL R"(
uniform vec3 u_extK[MAX_PLANETS];     // extinction (scatter + absorption) x sunset strength
uniform vec3 u_twiCol[MAX_PLANETS];   // twilight ambient color
uniform vec3 u_nightAmb[MAX_PLANETS]; // night ambient color
uniform float u_twiWidth[MAX_PLANETS];// twilight half-width in sunDot units

float sunDirect(int i, float s) {
  float w = u_twiWidth[i];
  return smoothstep(-0.33 * w, w, s);
}

vec3 groundLight(int i, float s) {
  float w = u_twiWidth[i];
  float airmass = 1.0 / max(s * 0.9 + 0.1, 0.05);
  vec3 sunCol = exp(-u_extK[i] * max(airmass - 2.0, 0.0));
  float twi = smoothstep(-1.6 * w, -0.2 * w, s) * (1.0 - smoothstep(-0.17 * w, 0.8 * w, s));
  float night = 1.0 - smoothstep(-1.6 * w, 0.0, s);
  return sunCol * sunDirect(i, s) + u_twiCol[i] * twi + u_nightAmb[i] * night;
}
)"

static const char* kFsVert = R"(#version 300 es
layout(location = 0) in vec2 a_pos;
void main() { gl_Position = vec4(a_pos, 0.0, 1.0); }
)";

static const char* kAtmoFrag = R"(#version 300 es
precision highp float;
#define MAX_PLANETS 10
uniform vec2 u_resolution;
uniform vec2 u_viewFocus;
uniform vec2 u_screenCenter;
uniform float u_viewScale;
uniform float u_viewRotation;
uniform int u_planetCount;
uniform vec2 u_planetPos[MAX_PLANETS];
uniform float u_planetRadius[MAX_PLANETS];
uniform float u_atmoRadius[MAX_PLANETS];
uniform vec2 u_sunPos;
uniform float u_time;
uniform float u_rayleighH;
uniform float u_rimH;
uniform float u_mieH;
uniform float u_sunIntensity;
uniform float u_extinction;
uniform float u_overlay;        // planet-face sky fill (0 near the surface -> 1 in space)
uniform int u_mode;             // 0 = sky band above the terrain, 1 = face fill below it
uniform sampler2D u_terrainTex; // terrain radius per angle (one row per planet)
// Per-planet sky identity (PlanetLook): scatter colors, brightness, and the
// pale ground haze. The day color comes from u_betaR; the sunset hue falls out
// of the same numbers through the extinction term.
uniform vec3 u_betaR[MAX_PLANETS];
uniform vec3 u_betaM[MAX_PLANETS];
uniform float u_skyGain[MAX_PLANETS];
uniform vec3 u_hazeCol[MAX_PLANETS];
uniform float u_horizonHaze;    // strength of the aerial haze band at the horizon (0 = off)
uniform int u_hazeIdx;          // planet the camera is at (its haze is fitted to the view)
uniform float u_hazeRef;        // radius the haze sits on for that planet (the ground under the player)
uniform float u_hazeView;       // haze scale height for that planet, world units
out vec4 fragColor;
)" LIGHT_GLSL R"(

// Terrain (surface) radius at a given outward direction, sampled from the
// silhouette LUT with linear wrap so the sky meets the ground exactly.
float terrainRadius(vec2 outward, int row) {
  float ang = degrees(atan(outward.y, outward.x));
  if (ang < 0.0) ang += 360.0;
  int n = textureSize(u_terrainTex, 0).x;
  float fidx = ang / 360.0 * float(n);
  int i0 = int(fidx) % n;
  int i1 = (i0 + 1) % n;
  float frac = fract(fidx);
  return mix(texelFetch(u_terrainTex, ivec2(i0, row), 0).r,
             texelFetch(u_terrainTex, ivec2(i1, row), 0).r, frac);
}

// Scattering coefficients (relative), adapted from Maxime Heckel's sky article.
// Rayleigh + Mie are per planet (u_betaR / u_betaM); the home world's values
// are the article's: (0.0058, 0.0135, 0.0331) blue, 0.008 achromatic haze.
const vec3 BETA_O = vec3(0.00065, 0.00188, 0.00008); // ozone absorption

// How far under the terrain outline the open-sky band keeps drawing (world
// units). See the gating in main().
const float SKY_UNDERLAP = 40.0;

void main() {
  // Reconstruct the world point under this pixel (inverse camera transform).
  vec2 pixel = vec2(gl_FragCoord.x, u_resolution.y - gl_FragCoord.y);
  vec2 centered = pixel - u_screenCenter;
  float c = cos(-u_viewRotation), s = sin(-u_viewRotation);
  vec2 unrot = vec2(c * centered.x - s * centered.y, s * centered.x + c * centered.y);
  vec2 world = unrot / u_viewScale + u_viewFocus;

  // Composite color + opacity so the sky OCCLUDES the stars where it's bright
  // (premultiplied "over"): day side washes the stars out, night side keeps them.
  vec3 accumCol = vec3(0.0);
  float accumA = 0.0;
  for (int i = 0; i < MAX_PLANETS; i++) {
    if (i >= u_planetCount) break;
    vec2 pc = u_planetPos[i];
    vec2 d = world - pc;
    float baseR = u_planetRadius[i];      // base radius (sky-gradient reference)
    float atmoR = u_atmoRadius[i];        // top of the atmosphere
    float dist = length(d);
    if (dist >= atmoR) continue;          // outside the atmosphere disk -> space

    // Directional sun: parallel rays from the sun's direction, so the lit
    // hemisphere is the side facing the sun.
    vec2 outward = d / max(dist, 0.0001);
    vec2 toSun = normalize(u_sunPos - pc);
    float sunDot = dot(outward, toSun);
    float dayNight = smoothstep(-0.25, 0.30, sunDot);

    // The actual terrain line at this angle: above it is open sky, below it is
    // the planet face. It only controls GATING (not color), so it never shows as
    // a color seam — at the surface it's where sky meets ground; from space the
    // face fills in with the very same sky and the boundary disappears.
    // The pass runs twice per frame: mode 0 draws only the open-sky band (so
    // the ridge layers can be painted over it and the terrain over those), and
    // mode 1 draws only the face fill (after the terrain, so the from-space
    // sky sphere still tints the rock).
    // The sky band (mode 0) runs a little way UNDER that line. The ground is
    // drawn afterwards, from the density grid, and covers it wherever there
    // is ground; the outline table only follows the grid to within a unit or
    // so, and a sky that stopped dead on the table would leave a sliver of
    // nothing — black, stars showing — wherever the table sits above the
    // ground actually drawn. The overlap is sky in every respect (haze, glow).
    float surfaceR = terrainRadius(outward, i);
    bool belowSurface = dist < surfaceR - (u_mode == 0 ? SKY_UNDERLAP : 0.0);
    if (u_mode == 0 && belowSurface) continue;
    if (u_mode == 1 && !belowSurface) continue;

    // ---- ONE sky color for the whole disk -----------------------------------
    // Radial position through the atmosphere: 0 at/below the surface, 1 at the
    // top. Over the planet face it pins to 0 (the surface sky continued inward).
    // Rayleigh blue is two bands: surface-dense (u_rayleighH) + inverted rim-dense
    // (u_rimH); Mie haze hugs the surface.
    float h = clamp((dist - baseR) / max(atmoR - baseR, 0.0001), 0.0, 1.0);
    float densR = exp(-h * u_rayleighH) + exp(-(1.0 - h) * u_rimH);
    float densM = exp(-h * u_mieH);

    // Air-mass of the sunlight (~1 overhead, large at the terminator); extinction
    // reddens it so sunsets *emerge*.
    vec3 betaR = u_betaR[i];
    vec3 betaM = u_betaM[i];
    float airmass = 1.0 / max(sunDot * 0.9 + 0.1, 0.05);
    vec3 extBeta = betaR + betaM + BETA_O;
    // Light reaching the low air has crossed more of it than light reaching
    // the top of the shell, so it is reddened more: at a low sun the horizon
    // goes orange while the sky above it is still blue. (No effect at noon,
    // where the path term is zero.)
    float path = max(airmass - 1.0, 0.0) * mix(1.35, 0.45, h);
    vec3 sunlight = exp(-extBeta * path * u_extinction);

    // Twilight: sky-scattered afterglow once the sun is at or under the
    // horizon — warm against the ground, cooling to the sky's own color
    // higher up. It outlasts the direct light by a long way, which is what
    // makes dusk a slow fade instead of a switch.
    float tw = u_twiWidth[i];
    float twi = smoothstep(-1.6 * tw, -0.1 * tw, sunDot) * (1.0 - smoothstep(-0.05, 0.9 * tw, sunDot));
    vec3 skyTint = betaR / max(max(betaR.r, betaR.g), max(betaR.b, 0.0001));
    // The warm end of the glow is the color of the sun itself seen through
    // the whole atmosphere (orange-red on a blue-sky world) while it is at
    // the horizon, sliding to the rose of the scattered afterglow as it sinks.
    vec3 sunLow = exp(-u_extK[i] * 11.7) * 1.7;
    vec3 warm = mix(u_twiCol[i], sunLow, smoothstep(-0.8 * tw, 0.15 * tw, sunDot));
    vec3 twiSky = mix(warm, skyTint * 0.30 + vec3(0.05, 0.02, 0.10), smoothstep(0.0, 0.30, h));

    // Sun glint + warm sunset band are limb-only (faded out toward the disk
    // centre by limbW) so they never smear a streak across the flat planet face.
    // They belong to the open-sky shell ABOVE the terrain only: over the planet
    // face (incl. mountain tops, which have a small nonzero h) we force limbW to 0
    // so the bright sunset band can't light up the peaks like snow at dusk.
    float limbW = smoothstep(0.05, 0.45, h);
    if (belowSurface) limbW = 0.0;
    float mieGlow = 1.0 + 2.0 * pow(max(sunDot, 0.0), 16.0) * limbW;
    float termBand = exp(-pow(sunDot * 2.0, 2.0) * 4.0) * limbW;
    vec3 rayleigh = betaR * densR;
    vec3 mie = betaM * densM * (mieGlow * 0.4 + termBand * 1.6 + 0.25);

    vec3 col = u_sunIntensity * u_skyGain[i] * sunlight * (rayleigh + mie) * dayNight;
    float opacity = dayNight * (densR * 0.8 + densM * 0.6) * 1.8;
    float airy = clamp(densR * 0.55 + densM * 0.5, 0.0, 1.0);
    col += twiSky * twi * 0.60 * airy;
    opacity = max(opacity, twi * 0.82 * airy);

    // Aerial haze at the horizon: a pale, luminous band in the lowest slice of
    // the air, so the sky lightens toward the land and the far ranges sit in
    // glow instead of against flat color. It takes the sunlight's extinction,
    // so it warms at dusk. Sky band only, and faded out on the climb to space
    // (the face fill below the terrain line has no matching term).
    if (!belowSurface) {
      // Physically the band is ~8% of the shell deep. For the world the
      // camera is at, it is also fitted to the view: zoomed in close, a band
      // that deep would cover the whole screen and wash the sky flat, so it
      // shrinks to stay a glow along the horizon and sits on the ground under
      // the player rather than on the planet's base radius.
      float hazeH = max((atmoR - baseR) * 0.085, 1.0);
      float hazeRef = baseR;
      if (i == u_hazeIdx) {
        float fit = clamp(u_hazeView / hazeH, 0.0, 1.0);
        hazeRef = mix(u_hazeRef, baseR, smoothstep(0.5, 1.0, fit));
        hazeH = max(min(hazeH, u_hazeView), 1.0);
      }
      float gh = exp(-max(dist - hazeRef, 0.0) / hazeH) * u_horizonHaze * (1.0 - u_overlay);
      // By day the band is the pale haze color in the sun's light; through
      // twilight it carries the afterglow, so the horizon keeps glowing after
      // the sun has gone.
      vec3 hazeLit = u_hazeCol[i] * 1.2 * (sunlight * 0.9 + 0.1) * dayNight + warm * twi * 0.95;
      col = mix(col, hazeLit, gh * 0.8);
      opacity = mix(opacity, max(opacity, max(dayNight, twi * 0.9)), gh * 0.8);
    }

    // Night side: a faint, almost-transparent tint of the sky color so the
    // shell stays visible against space instead of going fully black.
    float night = 1.0 - dayNight;
    col += betaR * 4.2 * densR * night;
    opacity += night * clamp(densR, 0.0, 1.0) * 0.22;
    opacity = clamp(opacity, 0.0, 1.0);

    // Soft top: the shell thins out over its last stretch instead of ending
    // on a hard edge, so from altitude the limb is a glow that falls off into
    // space rather than a cut-out disc.
    float topFade = 1.0 - smoothstep(0.84, 1.0, h);
    col *= topFade;
    opacity *= topFade;

    // Below the terrain line = planet face: only fill it with sky once you've
    // climbed out toward space, so the ground stays visible from up close.
    // (`belowSurface`, not the bare line: the sky band's overlap under the
    // line is sky, and has to be drawn at full strength to close the gap.)
    if (belowSurface) {
      col *= u_overlay;
      opacity *= u_overlay;
    }

    accumCol += min(col, vec3(1.3)) * (1.0 - accumA);
    accumA   += opacity * (1.0 - accumA);
  }
  fragColor = vec4(accumCol, accumA);   // premultiplied; drawn with GL_ONE, GL_ONE_MINUS_SRC_ALPHA
}
)";

static const char* kCloudFrag = R"(#version 300 es
precision highp float;
#define MAX_PLANETS 10
uniform vec2 u_resolution;
uniform vec2 u_viewFocus;
uniform vec2 u_screenCenter;
uniform float u_viewScale;
uniform float u_viewRotation;
uniform float u_time;
uniform int u_planetCount;
uniform vec2 u_planetPos[MAX_PLANETS];
uniform float u_planetOuterR[MAX_PLANETS];
uniform vec2 u_sunPos;
uniform float u_coverage;   // 0 = clear sky, 1 = overcast
uniform float u_falloff;    // how much coverage thins with altitude (0 = none, 1 = clears up high)
uniform float u_overlay;    // cloud deck over the planet disk (0 near surface -> 1 in space)
uniform float u_nightDarkness; // brightness of clouds on the deepest night side
uniform float u_softness;      // terminator half-width in sunDot units (matches the body)
uniform float u_groundClear;   // world units of clear air over the ground (no cloud haze)
uniform sampler2D u_terrainTex; // terrain radius per angle (one row per planet)
// Per-planet cloud identity (PlanetLook): coverage multiplier + lit/shaded color.
uniform float u_cover[MAX_PLANETS];
uniform vec3 u_cloudLit[MAX_PLANETS];
uniform vec3 u_cloudDark[MAX_PLANETS];
// Rain or snow over the viewer (0 = none): the deck there closes over, whatever
// the weather field below says.
uniform float u_storm[MAX_PLANETS];
out vec4 fragColor;
)" LIGHT_GLSL R"(

const float CLOUD_DRIFT = 0.004;

// Terrain radius at a given outward direction (matches the atmosphere shader), so
// the cloud deck meets the planet silhouette exactly instead of a smaller circle.
float terrainRadius(vec2 outward, int row) {
  float ang = degrees(atan(outward.y, outward.x));
  if (ang < 0.0) ang += 360.0;
  int n = textureSize(u_terrainTex, 0).x;
  float fidx = ang / 360.0 * float(n);
  int i0 = int(fidx) % n;
  int i1 = (i0 + 1) % n;
  float frac = fract(fidx);
  return mix(texelFetch(u_terrainTex, ivec2(i0, row), 0).r,
             texelFetch(u_terrainTex, ivec2(i1, row), 0).r, frac);
}

// A hash with no sin() in it (Dave Hoskins' hash12). The usual
// fract(sin(dot(p, k)) * 43758.5453) leans on the low bits of sin() of a
// number in the tens of thousands here, and phone GPUs do not compute
// those: the noise comes out in blocks and streaks. This one is fract,
// multiply and add, which every GPU does the same way. (The body shader
// keeps the old one: its numbers are small.)
float hash(vec2 p) {
  vec3 p3 = fract(vec3(p.xyx) * 0.1031);
  p3 += dot(p3, p3.yzx + 33.33);
  return fract((p3.x + p3.y) * p3.z);
}
float vnoise(vec2 p) {
  vec2 i = floor(p), f = fract(p);
  vec2 u = f * f * (3.0 - 2.0 * f);
  return mix(mix(hash(i), hash(i + vec2(1.0, 0.0)), u.x),
             mix(hash(i + vec2(0.0, 1.0)), hash(i + vec2(1.0, 1.0)), u.x), u.y);
}
float fbm(vec2 p) {
  float v = 0.0, a = 0.5;
  for (int i = 0; i < 4; i++) { v += a * vnoise(p); p *= 2.1; a *= 0.5; }
  return v;
}

void main() {
  vec2 pixel = vec2(gl_FragCoord.x, u_resolution.y - gl_FragCoord.y);
  vec2 centered = pixel - u_screenCenter;
  float c = cos(-u_viewRotation), s = sin(-u_viewRotation);
  vec2 unrot = vec2(c * centered.x - s * centered.y, s * centered.x + c * centered.y);
  vec2 world = unrot / u_viewScale + u_viewFocus;

  vec4 accum = vec4(0.0);
  for (int i = 0; i < MAX_PLANETS; i++) {
    if (i >= u_planetCount) break;
    vec2 d = world - u_planetPos[i];
    float dist = length(d);
    float outerR = u_planetOuterR[i];
    if (dist >= outerR) continue;
    // The disk (deck over the planet face) reaches the actual terrain silhouette,
    // so it lines up with the atmosphere face instead of stopping at a circle.
    vec2 outwardDir = d / max(dist, 0.0001);
    float surfaceR = terrainRadius(outwardDir, i);
    bool inDisk = dist <= surfaceR;
    // Over the planet face the cloud band has no thickness to traverse, so we
    // render it as a deck seen from above, faded in with altitude (u_overlay) so
    // the clouds continue across the planet face only once you're out in space.
    if (inDisk && u_overlay <= 0.0) continue;

    // Use the actual terrain silhouette as the handoff point between the
    // top-down cloud deck over the planet face and the edge-on atmospheric band.
    // They intentionally overlap around that line, which prevents a detached
    // "cloud disk plus separate cloud ring" look when viewed from space.
    float shellSpan = max(outerR - surfaceR, 1.0);
    float signedSurfaceAlt = dist - surfaceR;
    float shellHRaw = signedSurfaceAlt / shellSpan;
    float shellH = clamp(shellHRaw, 0.0, 1.0);
    float edgeFeather = max(shellSpan * 0.06, 32.0);
    float edgeT = smoothstep(-edgeFeather, edgeFeather, signedSurfaceAlt);
    float h = mix(0.5, shellH, edgeT);

    float deckDensity = u_overlay * (1.0 - smoothstep(0.0, edgeFeather, signedSurfaceAlt));
    float shellBand = smoothstep(-0.06, 0.22, shellHRaw) *
                      (1.0 - smoothstep(0.82, 1.0, shellH));
    // Clear air just over the ground: no cloud haze down where the walking
    // player, the posts and a parked ship stand (it washed their upper half
    // pale while their feet, below the ground line, stayed clear).
    shellBand *= smoothstep(u_groundClear * 0.3, u_groundClear, signedSurfaceAlt);
    float altDensity = max(deckDensity, shellBand);
    vec2 local = d;
    float density = fbm(local * 0.0008 + vec2(u_time * CLOUD_DRIFT, u_time * CLOUD_DRIFT * 0.4));
    // Large-scale, slowly-drifting "weather" field so coverage isn't uniform
    // around the planet: big clear patches and overcast regions. u_coverage is
    // the average; the weather term pushes local coverage above/below it.
    float weather = fbm(local * 0.00011 + vec2(u_time * CLOUD_DRIFT * 0.18, 7.3));
    weather = smoothstep(0.30, 0.72, weather);
    float localCoverage = clamp(u_coverage * (u_cover[i] * (0.25 + 1.6 * weather) + u_storm[i]), 0.0, 1.0);
    // Coverage peaks in the mid cloud band and thins toward BOTH the surface and
    // the top of the band, so clouds don't pile up on the ground or up high.
    // u_falloff sets how strongly the two edges thin out.
    float bump = 4.0 * h * (1.0 - h);   // 1.0 at mid-band, 0.0 at both edges
    localCoverage *= mix(1.0, bump, u_falloff);
    // Coverage shifts the noise threshold: high coverage lets more of the FBM
    // field through (overcast); low coverage keeps only the densest puffs.
    float lo = mix(0.78, 0.22, localCoverage);
    density = smoothstep(lo, lo + 0.24, density) * altDensity;
    if (density <= 0.0) continue;

    float alpha = 1.0 - exp(-density * 3.5);
    vec2 outward = d / max(dist, 0.0001);
    vec2 toSun = normalize(u_sunPos - u_planetPos[i]);   // directional sun
    float sunDot = dot(outward, toSun);
    float lit = smoothstep(-0.25, 0.45, sunDot);
    vec3 cloudColor = mix(u_cloudDark[i], u_cloudLit[i], lit);
    // Same graded light as the ground, but clouds stand high: the sun is
    // still on them a little after it has left the land below, so they are
    // the last things to glow at dusk and the first at dawn.
    cloudColor *= groundLight(i, sunDot + 0.10);

    // Premultiplied "over" composite (drawn with GL_ONE, GL_ONE_MINUS_SRC_ALPHA).
    accum.rgb += cloudColor * alpha * (1.0 - accum.a);
    accum.a   += alpha * (1.0 - accum.a);
  }
  fragColor = accum;
}
)";

// Planet body pass. Replaces the old marching-squares mesh + separate
// terminator multiply with ONE fullscreen pass that samples the destructible
// density field (TerrainField's corner grid, mirrored into an R16F texture) per
// pixel. The 0 iso-line is the rock surface, anti-aliased against the pixel
// footprint so edges stay smooth at any zoom. Far planets (without a live
// field) render through the same path from their silhouette LUT rows. On top
// of the fill it computes, per pixel:
//   - material: altitude-banded color (dark basins -> rock -> ragged snow caps)
//     with FBM grain, the live-shader port of the original's baked planet
//     texture (planet.js generateSurfaceTexture);
//   - slope lighting from the SDF gradient (the true 2D surface normal, so it
//     also lights the walls of dug craters and tunnels);
//   - the day/night terminator (formerly its own multiply pass, merged here);
//   - cave interior: open cells BELOW the silhouette render as near-black rock
//     backdrop instead of letting stars shine through the planet.
static const char* kBodyFrag = R"(#version 300 es
precision highp float;
#define MAX_PLANETS 10
uniform vec2 u_resolution;
uniform vec2 u_viewFocus;
uniform vec2 u_screenCenter;
uniform float u_viewScale;
uniform float u_viewRotation;
uniform int u_planetCount;
uniform vec2 u_planetPos[MAX_PLANETS];
uniform float u_planetMaxR[MAX_PLANETS];   // silhouette bound (-1e9 = skip, e.g. the sun)
uniform float u_baseRadius[MAX_PLANETS];   // altitude-band reference
uniform float u_noiseBand[MAX_PLANETS];    // terrain noise intensity (band thickness)
uniform vec3 u_tone[MAX_PLANETS * 5];      // five flat terrain tones per planet (basin..cap)
uniform vec4 u_dirt[MAX_PLANETS];          // the earth under the ground, and how much a hole shows it (PlanetLook::dirt, underDirt)
uniform vec3 u_deepRock[MAX_PLANETS];      // the rock under the earth, on such a world (PlanetLook::rockShade)
uniform int u_activeField;      // planet index using the density texture (-1 = none)
uniform vec2 u_sunPos;
uniform float u_nightDarkness;  // brightness floor of the deepest night side
uniform float u_softness;       // terminator half-width in sunDot units
uniform sampler2D u_terrainTex; // terrain radius per angle (one row per planet)
uniform sampler2D u_fieldTex;   // R16F corner density grid (LINEAR-filtered)
uniform sampler2D u_carveTex;   // R16F: signed distance to dug space, in a window round the player
uniform sampler2D u_fillTex;    // R16F: depth inside dirt built by players, the same window (CarveMap: Fill)
uniform int u_anyFill;          // any built at all (else it is not read)
uniform vec2 u_carveOrigin;     // world position of its sample (0,0)
uniform float u_carveCell;      // world units between samples
uniform float u_carveSize;      // samples per side; 0 = nothing dug here
uniform float u_walkDrop;       // dug space is drawn this far below where it physically is
uniform float u_mouthRise;      // how far the far rim of a hole's mouth arches up at its middle
uniform float u_mouthRound;     // how far in from a hole's wall its rims take to round off
// Front-ground veil (second run of this pass, after the player is drawn).
uniform int u_veilPass;         // 1 = draw only the veil; 2 = cave mask (see drawCaveMask); 3 = only built dirt
uniform float u_veilTop;        // the front strip of ground, as world units below
uniform float u_veilBottom;     //   the terrain line: where it starts (at the middle
                                //   of a hole's near rim) and where it ends
uniform float u_veilAlpha;      // how see-through it gets around a player who is down a hole
uniform vec2 u_playerPos;       // where the player is
uniform float u_playerIn;       // 0 = on the surface, 1 = down a hole
// Burn: the last few cutter bites, still hot. xy = where (true position),
// z = heat 1 -> 0 as it cools, w = radius.
#define MAX_BURNS 12
uniform vec4 u_burn[MAX_BURNS];
uniform int u_burnCount;
// Cave lights: the glowing crystals and mushrooms nearest the camera, and the
// player's own lamp. xy = where (true position), z = radius; and its color.
#define MAX_GLOW 14
uniform vec4 u_glow[MAX_GLOW];
uniform vec3 u_glowCol[MAX_GLOW];
uniform int u_glowCount;
// Natural cave mouths near the view: x = angle (degrees), y = half-width
// (degrees). Their rims are uneven; a dug hole's are clean.
#define MAX_MOUTHS 8
uniform vec2 u_natMouth[MAX_MOUTHS];
uniform int u_natMouthCount;
// A hole is the ground it was cut in, a shade darker the deeper it goes:
// darkest (u_holeFloor x the ground) from u_holeDepth down, never black.
uniform float u_holeFloor;
uniform float u_holeDepth;
uniform vec2 u_fieldOrigin;     // world position of corner (0,0)
uniform float u_fieldCell;      // world units per grid cell
uniform vec2 u_fieldSize;       // corner counts (w,h)
out vec4 fragColor;
)" LIGHT_GLSL R"(

float terrainRadius(vec2 outward, int row) {
  float ang = degrees(atan(outward.y, outward.x));
  if (ang < 0.0) ang += 360.0;
  int n = textureSize(u_terrainTex, 0).x;
  float fidx = ang / 360.0 * float(n);
  int i0 = int(fidx) % n;
  int i1 = (i0 + 1) % n;
  float frac = fract(fidx);
  return mix(texelFetch(u_terrainTex, ivec2(i0, row), 0).r,
             texelFetch(u_terrainTex, ivec2(i1, row), 0).r, frac);
}

// Signed density at a world point: > 0 inside rock, < 0 in open space, 0 at the
// surface. CLAMP_TO_EDGE returns the (very negative) border corners outside the
// grid, so out-of-range reads correctly as open space.
float fieldDensity(vec2 world) {
  vec2 uv = ((world - u_fieldOrigin) / u_fieldCell + 0.5) / u_fieldSize;
  return texture(u_fieldTex, uv).r;
}

float hash(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453); }
float vnoise(vec2 p) {
  vec2 i = floor(p), f = fract(p);
  vec2 u = f * f * (3.0 - 2.0 * f);
  return mix(mix(hash(i), hash(i + vec2(1.0, 0.0)), u.x),
             mix(hash(i + vec2(0.0, 1.0)), hash(i + vec2(1.0, 1.0)), u.x), u.y);
}
float fbm(vec2 p) {
  float v = 0.0, a = 0.5;
  for (int i = 0; i < 4; i++) { v += a * vnoise(p); p *= 2.1; a *= 0.5; }
  return v;
}

// Density for planet i at a world point: the live grid for the active-field
// planet, a radial pseudo-SDF from the silhouette row for everyone else. Both
// have ~unit gradient, so one material/lighting path serves near and far
// planets alike (far ones just can't have caves).
// Signed distance to what has been DUG at a world point (CarveMap): negative
// inside a hole. A large positive number where nothing has been dug, or
// outside the window.
float carveDist(vec2 world) {
  if (u_carveSize < 1.0) return 1.0e4;
  vec2 g = (world - u_carveOrigin) / u_carveCell;
  if (g.x < 0.0 || g.y < 0.0 || g.x > u_carveSize - 1.0 || g.y > u_carveSize - 1.0) return 1.0e4;
  return texture(u_carveTex, (g + 0.5) / u_carveSize).r;
}
// How deep inside built dirt (> 0) a world point is.
float fillDist(vec2 world) {
  if (u_carveSize < 1.0 || u_anyFill == 0) return -1.0e4;
  vec2 g = (world - u_carveOrigin) / u_carveCell;
  if (g.x < 0.0 || g.y < 0.0 || g.x > u_carveSize - 1.0 || g.y > u_carveSize - 1.0) return -1.0e4;
  return texture(u_fillTex, (g + 0.5) / u_carveSize).r;
}

// How much of the ground's light is left at a depth into a hole: 0.88 for a
// scratch (still a step darker than the ground, so it reads as a hole), easing
// down to u_holeFloor at u_holeDepth and flat below that. Ease-out, so most of
// the darkening happens in the first stretch: the first few bites show.
float holeShade(float depth) {
  float x = clamp(depth / max(u_holeDepth, 1.0), 0.0, 1.0);
  float k = (1.0 - x) * (1.0 - x);
  return mix(u_holeFloor, 0.88, k);
}

float planetDensity(int i, vec2 wpt) {
  if (i == u_activeField) return fieldDensity(wpt);
  vec2 dd = wpt - u_planetPos[i];
  float dl = length(dd);
  return terrainRadius(dd / max(dl, 0.0001), i) - dl;
}


void main() {
  // Reconstruct the world point under this pixel (inverse camera transform).
  vec2 pixel = vec2(gl_FragCoord.x, u_resolution.y - gl_FragCoord.y);
  vec2 centered = pixel - u_screenCenter;
  float c = cos(-u_viewRotation), s = sin(-u_viewRotation);
  vec2 unrot = vec2(c * centered.x - s * centered.y, s * centered.x + c * centered.y);
  vec2 world = unrot / u_viewScale + u_viewFocus;

  // Edge anti-aliasing width: both density sources are ~unit-gradient signed
  // distances, so one screen pixel spans ~1/viewScale density units. Analytic
  // (not fwidth) so it stays well-defined inside the divergent planet loop.
  float aaw = max(1.5 / u_viewScale, 0.0001);

  vec3 accumCol = vec3(0.0);
  float accumA = 0.0;
  for (int i = 0; i < MAX_PLANETS; i++) {
    if (i >= u_planetCount) break;
    vec2 d = world - u_planetPos[i];
    float dist = length(d);
    // (Built dirt can stand over the highest peak: room for a tower.)
    float topR = u_planetMaxR[i] + u_fieldCell * 2.0 + (i == u_activeField && u_anyFill == 1 ? 400.0 : 0.0);
    if (dist > topR) continue;
    vec2 outward = d / max(dist, 0.0001);
    if (u_veilPass == 3) {
      // Dirt built by players (CarveMap: Fill), a run of its own after what
      // stands behind the walking line, so a wall hides the trees and huts
      // behind it. Drawn as a hole is, at the point it stands for
      // (u_walkDrop lower: a mound stands on the walking line, where boots
      // are), and only where it adds ground that is not there already: dirt
      // pressed into the rock is just rock. Set like cement (the user,
      // 2026-12-08: "maybe we should make it like cement color. I looks kind
      // of gross if we leave it brown"): one pale grey on every world, so
      // what was built never passes for ground, mottled a little (soft
      // blotches, no specks: the art is flat) (fixed to the world, so it does not swim), in the hour's light, the
      // top edge catching the sky and the rest of the edge a shade darker.
      if (i != u_activeField) continue;
      vec2 Pf = world + outward * u_walkDrop;
      float builtIn = fillDist(Pf);
      if (builtIn <= -2.0 * aaw) continue;
      float there = min(planetDensity(i, Pf), carveDist(Pf));
      float built = clamp(builtIn / aaw + 0.5, 0.0, 1.0) * (1.0 - clamp(there / aaw + 0.5, 0.0, 1.0));
      if (built <= 0.0) continue;
      float sd = dot(outward, normalize(u_sunPos - u_planetPos[i]));
      // (The edge of the heap, not of each ball in it: open space this close.)
      vec2 side = vec2(-outward.y, outward.x) * 4.0, upw = outward * 4.0;
      float over = fillDist(Pf + upw);
      float edge = min(min(fillDist(Pf + side), fillDist(Pf - side)), min(over, fillDist(Pf - upw)));
      float rim = 1.0 - smoothstep(-4.0, 0.0, edge);
      float top = 1.0 - smoothstep(-4.0, 0.0, over);      // the top of it catches the sky
      vec2 lp = Pf - u_planetPos[i];
      float mottle = 0.93 + 0.07 * vnoise(lp / 9.0) + 0.03 * vnoise(lp / 2.5);
      vec3 cement = vec3(0.70, 0.70, 0.67) * mottle;
      vec3 dirtCol = cement * groundLight(i, sd) * (1.0 - 0.22 * rim + 0.22 * top);
      accumCol += dirtCol * built * (1.0 - accumA);
      accumA += built * (1.0 - accumA);
      continue;
    }
    float surfaceR = terrainRadius(outward, i);
    // The terrain as generated: anti-aliased rock coverage across its 0 line.
    float terrain = planetDensity(i, world);
    float terrainRock = clamp(terrain / aaw + 0.5, 0.0, 1.0);

    // Dug space. The ground is drawn as seen from above at an angle: the
    // terrain line is the FAR edge of the ground, and the walking line — where
    // the player stands and digs — shows u_walkDrop below it (that is why the
    // astronaut's boots are drawn below the terrain line). So a hole is drawn
    // that same distance below where it physically is: its mouth opens at the
    // walking line with a strip of ground still behind it, and its floor is
    // where the boots of someone standing in it are drawn. This pixel shows a
    // hole if the true point it stands for (P) was rock and has been cut.
    float dug = 0.0;
    float dugCover = 0.0;      // dug, a pixel wider: what the front ground has to cover
    float cutEdge = 1.0e4;     // at P: distance into the rock from the nearest cut
    float mouth = 0.0;         // 0 at a hole's wall at ground level .. 1 toward its middle
    float riseK = 1.0;         // a natural mouth's rims wander: how far the far rim
    float sagK = 1.0;          //   rises / the near rim sags here, against the clean ellipse
    float under = surfaceR - dist;             // how far below the terrain line
    vec2 P = world + outward * u_walkDrop;
    float rise = 0.0;          // how far the far rim lifts this pixel's P (see below)
    float nat = 0.0;           // 1 = this column is a natural cave's mouth
    float holeH = 0.0;         // how deep the hole under this column goes (mouth columns only)
    if (i == u_activeField && u_carveSize > 0.5) {
      // The mouth. A round hole in the ground, seen from a low angle, is an
      // ellipse lying on the walking line: its far rim arches up behind the
      // middle of the hole, its near rim sags below it, and the two meet at
      // the hole's sides. `inside` is how far this column is from the hole's
      // wall at ground level (0 outside any hole that breaks the surface);
      // `mouth` turns that into a quarter-circle, so both rims leave the wall
      // rounded rather than at a corner. The far rim is made by easing the
      // drop off — near the top only, so floors further down stay exactly
      // where boots are drawn; the near rim is the edge of the front ground
      // (below).
      float inside = max(-carveDist(u_planetPos[i] + outward * (surfaceR - 2.0)), 0.0);
      float fromMiddle = 1.0 - clamp(inside / u_mouthRound, 0.0, 1.0);
      mouth = sqrt(max(1.0 - fromMiddle * fromMiddle, 0.0));
      // A natural cave's mouth is not a clean ellipse: its rims wander, in
      // lumps a few strides long (shape, not grain — flat fills either side).
      if (mouth > 0.0) {
        float angDeg = degrees(atan(outward.y, outward.x));
        for (int k = 0; k < MAX_MOUTHS; k++) {
          if (k >= u_natMouthCount) break;
          float da = abs(mod(angDeg - u_natMouth[k].x + 540.0, 360.0) - 180.0);
          if (da < u_natMouth[k].y) nat = 1.0;
        }
        float along = radians(angDeg) * u_baseRadius[i];
        riseK = mix(1.0, 0.45 + 0.90 * vnoise(vec2(along * 0.050, 7.3)), nat);
        sagK = mix(1.0, 0.35 + 1.30 * vnoise(vec2(along * 0.043, 31.9)), nat);
        // How deep the hole is under this column: march down from the terrain
        // line until the carve layer says rock, and put the floor where its
        // value crosses zero between the last two samples. That moves
        // smoothly from column to column (and as you cut), so the mouth's
        // shade has no seams. A natural mouth opens onto a tunnel that runs
        // sideways, which a straight-down look would call a trench: it
        // counts as deep.
        if (u_veilPass == 0) {
          if (nat > 0.5) {
            holeH = u_holeDepth;
          } else {
            float prevD = 2.0;
            float prevC = min(carveDist(u_planetPos[i] + outward * (surfaceR - prevD)), -0.001);
            holeH = prevD;
            for (int k = 1; k < 40; k++) {
              float dk = 2.0 + 12.0 * float(k);
              if (dk > u_holeDepth + 12.0) break;
              float ck = carveDist(u_planetPos[i] + outward * (surfaceR - dk));
              if (ck >= 0.0) { holeH = prevD + (dk - prevD) * prevC / (prevC - ck); break; }
              prevD = dk; prevC = ck; holeH = dk;
            }
            holeH = min(holeH, u_holeDepth);   // past that, deeper looks the same
          }
        }
      }
      rise = u_mouthRise * riseK * mouth * (1.0 - smoothstep(4.0, 26.0, under));
      P = world + outward * (u_walkDrop - rise);
      float tP = planetDensity(i, P);
      float cP = carveDist(P);
      float wasRock = clamp(tP / aaw + 0.5, 0.0, 1.0);
      // (Tested against the carve alone: "not rock" is also true along the
      // terrain's own anti-aliased edge, which would draw a hairline of hole
      // the whole length of the walking line.)
      dug = wasRock * (1.0 - clamp(cP / aaw + 0.5, 0.0, 1.0));
      // Solid wherever `dug` is anything at all, so ground laid back over a
      // hole leaves no dark thread along the hole's anti-aliased walls.
      dugCover = wasRock * (1.0 - clamp(cP / aaw - 0.5, 0.0, 1.0));
      if (tP > 0.0) cutEdge = cP;
    }
    float rock = terrainRock * (1.0 - dug);
    // Cave interior: open space that sits below the outer silhouette (a
    // natural pocket). Rendered opaque so stars never show through.
    float below = 1.0 - smoothstep(surfaceR - u_fieldCell, surfaceR, dist);
    // A hole you dug always shows the darker rock behind it, however shallow,
    // so it reads as a hole rather than a window onto the sky.
    float cave = max(below * (1.0 - terrainRock), dug);
    // How much the ground in front covers whatever has been dug at this
    // pixel (the veil pass, below, is what lays it over). It begins at the
    // hole's near rim — a curve: on the walking line where the hole's wall
    // is, sagging to u_veilTop at its middle.
    //  - Seen from the surface, it covers everything: a hole is its mouth
    //    and nothing else, the shaft under it is out of sight.
    //  - Down a hole, you get the cutaway: the front strip thins around you
    //    so you can see yourself behind it, and below the strip the rock is
    //    simply open.
    float cover = 0.0;
    float wallCover = 0.0;     // the same, for the rock beside a hole (see Burn)
    if (i == u_activeField) {
      float rim = mix(u_walkDrop, u_walkDrop + (u_veilTop - u_walkDrop) * sagK, mouth);
      float strip = 1.0 - smoothstep(u_veilBottom - 5.0, u_veilBottom + 5.0, under);
      float nearPlayer = 1.0 - smoothstep(90.0, 170.0, distance(world, u_playerPos));
      float stripCover = mix(1.0, u_veilAlpha, u_playerIn * nearPlayer);
      float covered = mix(1.0 - u_playerIn, stripCover, strip);
      cover = covered * smoothstep(rim - 1.0, rim + 1.0, under);
      // Rock beside a hole starts exactly at the rim, where `cover` is still
      // fading in; taken from just above it so no thread of scorch is left
      // showing along the walking line.
      wallCover = covered * smoothstep(rim - 3.0, rim - 1.0, under);
    }
    // The veil pass only cares about dug space the front ground covers;
    // everything else is the main pass's business.
    float veil = 0.0;
    // The cave mask: just the cave's open space, as drawn. No color, only a
    // stencil mark where the hole is solid (cave formations are clipped to
    // it, so the wall they grow out of hides their roots).
    if (u_veilPass == 2) {
      if (i != u_activeField || dug < 0.5) continue;
      fragColor = vec4(0.0);
      return;
    }
    if (u_veilPass == 1) {
      if (i != u_activeField) continue;
      veil = dugCover * cover;
      if (veil <= 0.0) continue;
    } else if (rock <= 0.0 && cave <= 0.0) continue;

    // Where the sun stands here (the light model below turns it into light).
    vec2 toSun = normalize(u_sunPos - u_planetPos[i]);
    float sunDot = dot(outward, toSun);

    // Surface normal from the SDF gradient: the density gradient points into
    // the rock, so its negation is the outward normal — valid on mountain
    // flanks AND inside dug pits. Faded out away from surfaces (large density)
    // so deep rock doesn't pick up radial striping.
    float e = u_fieldCell * 0.5;
    float gx = planetDensity(i, world + vec2(e, 0.0)) - planetDensity(i, world - vec2(e, 0.0));
    float gy = planetDensity(i, world + vec2(0.0, e)) - planetDensity(i, world - vec2(0.0, e));
    vec2 g = vec2(gx, gy);
    float slopeLight = 0.0;   // -1 shadow flank .. +1 sun-facing flank
    if (dot(g, g) > 1e-6) {
      vec2 N = -normalize(g);
      float skin = 1.0 - smoothstep(0.0, u_fieldCell * 6.0, terrain);
      slopeLight = dot(N, toSun) * skin;
    }

    // ---- Minimal banded material (see docs/art-style.md) -------------------
    // Five flat terrain tones picked by altitude, band boundaries jittered by
    // low-frequency FBM so they stay ragged organic shorelines instead of
    // concentric rings. No per-pixel grain: flat color fields ARE the style.
    vec2 local = d;
    float n = fbm(local * 0.00005);
    float altFrac = clamp((dist - u_baseRadius[i]) / max(u_noiseBand[i], 1.0), 0.0, 1.0);
    float ragged = altFrac + (n - 0.5) * 0.30;
    // The tones are per planet (PlanetLook::tones) — the archetype swaps the
    // palette, the banding rule stays the same on every world.
    // Band edges are anti-aliased against the pixel footprint (bw = about a
    // pixel and a half, in altitude-fraction units), so the boundaries stay
    // crisp flat-color shorelines up close and soften only when zoomed out.
    vec3 tBasin = u_tone[i * 5];
    float bw = clamp(aaw / max(u_noiseBand[i], 1.0), 0.0015, 0.02);
    vec3 col = mix(tBasin, u_tone[i * 5 + 1], smoothstep(0.18 - bw, 0.18 + bw, ragged));
    col = mix(col, u_tone[i * 5 + 2], smoothstep(0.44 - bw, 0.44 + bw, ragged));
    col = mix(col, u_tone[i * 5 + 3], smoothstep(0.62 - bw, 0.62 + bw, ragged));
    col = mix(col, u_tone[i * 5 + 4], smoothstep(0.78 - bw, 0.78 + bw, ragged));
    // A world whose ground is grass (PlanetLook::underDirt) has layers under
    // it, by depth below the terrain line: the ground's own tone for the
    // meadow you see from the surface (SOIL_AT deep: the front strip and a
    // little more), then earth, then rock from ROCK_AT down. Their edges
    // wave gently with the ground, never ruled straight, and stay flat
    // fields like the bands above.
    float soilK = 0.0;
    if (u_dirt[i].a > 0.0) {
      const float SOIL_AT = 90.0, ROCK_AT = 320.0;
      float wob = (fbm(local * 0.004) - 0.5) * 44.0;
      float aa = max(aaw, 1.0);
      // (Only under the grass: under the rock and snow up high it is rock.)
      float grassK = 1.0 - smoothstep(0.62 - bw, 0.62 + bw, ragged);
      soilK = smoothstep(SOIL_AT + wob - aa, SOIL_AT + wob + aa, under) * u_dirt[i].a * grassK;
      float rockK = smoothstep(ROCK_AT + wob * 2.0 - aa, ROCK_AT + wob * 2.0 + aa, under);
      col = mix(col, mix(u_dirt[i].rgb, u_deepRock[i], rockK), soilK);
    }

    // Lighting. The day/night sweep is the smooth graded light above — the
    // tones stay flat fields, the light across them changes slowly. Slopes
    // turned well away from the sun drop one step, with a soft edge, and only
    // while there is direct sun to be turned away from.
    float flank = smoothstep(0.35, 0.75, -slopeLight);
    vec3 lightK = groundLight(i, sunDot) * (1.0 - 0.36 * flank * sunDirect(i, sunDot));
    col *= lightK;
    // The ground as it is here, before any burn or cave light: what a hole
    // cut here is a darker shade of.
    vec3 ground = col;
    // What a hole or cave here is cut in: the ground itself, or (under
    // grass) the earth, PlanetLook::underDirt. Snow stays snow.
    float capK = smoothstep(0.78 - bw, 0.78 + bw, ragged);
    vec3 cutIn = mix(ground, u_dirt[i].rgb * lightK, u_dirt[i].a * (1.0 - capK) * (1.0 - soilK));

    // Burn. Rock right beside a cut is scorched — a dark burnt rim that stays
    // — and where the cutter has just been it is still glowing: the last few
    // bites heat the rock around them and cool over a second or two. The glow
    // is emitted, not lit, so it shows at night.
    float heat = 0.0;
    if (i == u_activeField && u_veilPass == 0) {
      for (int k = 0; k < MAX_BURNS; k++) {
        if (k >= u_burnCount) break;
        vec2 bd = P - u_burn[k].xy;
        heat += u_burn[k].z * u_burn[k].z * 0.55 * exp(-dot(bd, bd) / (u_burn[k].w * u_burn[k].w));
      }
      heat = min(heat, 1.0);
      // The walls of a hole are behind the front ground, so the scorch shows
      // only as far as that ground lets it (not at all from the surface). The
      // glow is light, and some of it comes through regardless.
      float scorch = (1.0 - smoothstep(0.0, 7.0, cutEdge)) * (1.0 - wallCover);
      col *= 1.0 - 0.45 * scorch;
      // Orange through the rim, a thin yellow line right on the cut face.
      float hotRim = 1.0 - smoothstep(0.0, 9.0, cutEdge);
      float hotLine = 1.0 - smoothstep(0.0, 2.5, cutEdge);
      col += (vec3(1.0, 0.34, 0.07) * heat * hotRim * 0.75 + vec3(1.0, 0.80, 0.40) * heat * hotLine * 0.55) *
             (1.0 - 0.6 * wallCover);
    }

    // Cave light: what the glowing things (and the player's lamp) throw. It
    // falls on the back wall of the cave (below) and catches the rock right
    // at the cave's edge. Emitted, so it is there at night too.
    vec3 glow = vec3(0.0);
    if (i == u_activeField && u_veilPass == 0) {
      for (int k = 0; k < MAX_GLOW; k++) {
        if (k >= u_glowCount) break;
        vec2 gd = P - u_glow[k].xy;
        glow += u_glowCol[k] * exp(-dot(gd, gd) / (u_glow[k].z * u_glow[k].z));
      }
      // Many lights close together pool; they don't add up to white.
      glow /= 1.0 + 1.6 * dot(glow, vec3(0.34));
      col += glow * (1.0 - smoothstep(0.0, 12.0, cutEdge)) * (1.0 - wallCover) * 0.26;
    }

    // Front-ground veil. The ground is drawn as if seen from above at an
    // angle: the terrain line is its FAR edge, and the strip just below that
    // line is ground in front of the walking line — where the plants in front
    // of you stand. A shaft dug at the walking line is BEHIND that strip. So
    // where a hole passes behind it, the ground is drawn back over the hole
    // (and over whoever is in it), in its own color — `cover` says how
    // solidly: completely from the surface, see-through around a player who
    // is down there.
    if (u_veilPass == 1) {
      accumCol += col * veil * (1.0 - accumA);
      accumA += veil * (1.0 - accumA);
      continue;
    }

    // Cave interior: the ground it was cut in, a shade darker the deeper the
    // part of it you are looking at — so a scratch is barely darker than the
    // ground, a deep shaft or a cave levels off at u_holeFloor of it, and
    // nothing is ever black. Bands run straight through: a hole in snow is
    // darker snow.
    //  - In section (the cutaway, and natural pockets in the cross-section)
    //    that is how far below the terrain line the point shown physically is.
    //  - In a hole's mouth, seen from the surface, you see its far wall from
    //    the lip down: lit at the far rim, falling in ONE smooth fall to the
    //    depth of the hole under it at the near rim. So a dent stays light
    //    across its whole mouth and a deep shaft still reads deep.
    float farRim = u_walkDrop - u_mouthRise * riseK * mouth;
    float nearRim = mix(u_walkDrop, u_walkDrop + (u_veilTop - u_walkDrop) * sagK, mouth);
    float sectionDepth = max(under - (u_walkDrop - rise) * dug, 0.0);
    float wallT = clamp((under - farRim) / max(nearRim - farRim, 1.0), 0.0, 1.0);
    // The mouth view hands over to the section only once the front ground
    // covers it fully (nearRim + 1), so no lighter sliver shows at the rim.
    float inMouth = smoothstep(0.0, 0.35, mouth) * (1.0 - smoothstep(nearRim + 1.0, nearRim + 3.0, under)) *
                    (1.0 - u_playerIn);
    float depthShown = mix(sectionDepth, holeH * wallT, inMouth);
    vec3 caveCol = cutIn * holeShade(depthShown);
    caveCol += vec3(0.60, 0.20, 0.05) * heat * dug * 0.30;   // the hole is lit by its own hot walls
    caveCol += glow * dug * 0.55;                            // ...and by whatever glows in it

    float alpha = clamp(rock + cave, 0.0, 1.0);
    vec3 rgb = col * rock + caveCol * cave;
    accumCol += rgb * (1.0 - accumA);
    accumA += alpha * (1.0 - accumA);
  }
  if (u_veilPass == 2) discard;         // the mask marks open cave space only
  if (accumA <= 0.0) discard;           // (nothing here: leave the pixel alone altogether)
  fragColor = vec4(accumCol, accumA);   // premultiplied "over"
}
)";

// ============================================================================
// Water (see docs/art-style.md). A world's water stands at one level, a circle
// round its center (Planet::seaRadius): wherever the ground dips below it there
// is a pond, a lake or a sea, and whatever has been dug that connects to one is
// flooded up to the same level. Drawn in two runs of this shader:
//
//   mode 0  the water itself, BEHIND the crust — a disc at the sea's radius,
//           laid down before the body pass, which then paints the rock over
//           it. So it shows exactly where the ground is lower than the water,
//           with the body pass's own anti-aliased ground line as its bed.
//           (The original game's "water disk behind the planet".)
//   mode 1  the water IN FRONT of whoever is in it — run after the ship and
//           the astronaut are drawn. The ground is seen from above at an
//           angle, with the walking line u_walkDrop below the terrain line
//           (see the body shader), and the water is drawn the same way: its
//           surface runs from its far edge (the level itself) down to where it
//           meets the walking line, u_walkDrop lower. That strip is the far
//           part of the surface, behind the walker; from there down the water
//           is in front of them, and tints whatever is in it. This run also
//           puts the water into flooded holes and tunnels.
//   mode 2  the water over the bed in front of the walking line — run after
//           the front-ground veil. The strip of ground just below the terrain
//           line is ground in front of the walker (where the nearest plants
//           stand on land); under a lake that strip is lake bed, seen through
//           the water standing on it. So it is tinted too, the more the deeper
//           the water there — nothing at the shore — and so is the front
//           ground the veil lays back over a hole dug in the bed.
//
// The style is the ground's: flat fields (far surface, shallows, deep water),
// lit by the hour's light, no grain. The only motion is a slow swell on the
// surface line and a few short glints drifting along the far strip.
// ============================================================================
// ============================================================================
// The ship's exhaust: the fluid grid (graphics/plume.h) as a patch of the
// world. Fire is emitted light, one smooth ramp: a white core, pale blue
// around it, a deep blue edge (a clean, hot burn; the ship's engine glow is
// the same blue). Only the densest of the hot gas shows as flame, so the
// flame is a short, tight jet inside the wider push of the exhaust. Smoke is
// one tone in the hour's light, as thick as there is smoke in the way. Both
// soft, like the sky and the clouds (docs/art-style.md: gradients belong to
// the air).
// ============================================================================
static const char* kPlumeFrag = R"(#version 300 es
precision highp float;
uniform vec2 u_resolution;
uniform vec2 u_viewFocus;
uniform vec2 u_screenCenter;
uniform float u_viewScale;
uniform float u_viewRotation;
uniform sampler2D u_plume;      // r = fire, g = smoke
uniform vec2 u_origin;          // the grid's corner (world)
uniform float u_span;           // how far across it is (world units)
uniform float u_cells;          // ...and in cells
uniform vec3 u_smoke;           // the smoke's tone in this hour's light
uniform vec3 u_glow;            // what the fire adds to smoke beside it
uniform float u_blue;           // the flame's colour: 0 red-orange .. 1 blue (gDebug.flameBlue)
out vec4 fragColor;

// A smooth (bicubic B-spline) read of the grid from four bilinear taps, so a
// close zoom shows soft billows and not the cells.
vec4 cubic(float v) {
  vec4 n = vec4(1.0, 2.0, 3.0, 4.0) - v;
  vec4 s = n * n * n;
  float x = s.x;
  float y = s.y - 4.0 * s.x;
  float z = s.z - 4.0 * s.y + 6.0 * s.x;
  float w = 6.0 - x - y - z;
  return vec4(x, y, z, w) * (1.0 / 6.0);
}
vec2 gas(vec2 uv) {
  vec2 tc = uv * u_cells - 0.5;
  vec2 f = fract(tc);
  tc -= f;
  vec4 xc = cubic(f.x), yc = cubic(f.y);
  vec4 c = tc.xxyy + vec2(-0.5, 1.5).xyxy;
  vec4 s = vec4(xc.xz + xc.yw, yc.xz + yc.yw);
  vec4 off = (c + vec4(xc.yw, yc.yw) / s) / u_cells;
  vec2 s0 = texture(u_plume, off.xz).rg, s1 = texture(u_plume, off.yz).rg;
  vec2 s2 = texture(u_plume, off.xw).rg, s3 = texture(u_plume, off.yw).rg;
  float sx = s.x / (s.x + s.y), sy = s.z / (s.z + s.w);
  return mix(mix(s3, s2, sx), mix(s1, s0, sx), sy);
}

void main() {
  vec2 pixel = vec2(gl_FragCoord.x, u_resolution.y - gl_FragCoord.y);
  vec2 centered = pixel - u_screenCenter;
  float c = cos(-u_viewRotation), s = sin(-u_viewRotation);
  vec2 unrot = vec2(c * centered.x - s * centered.y, s * centered.x + c * centered.y);
  vec2 world = unrot / u_viewScale + u_viewFocus;
  vec2 uv = (world - u_origin) / u_span;
  if (uv.x <= 0.0 || uv.y <= 0.0 || uv.x >= 1.0 || uv.y >= 1.0) discard;
  vec2 g = max(gas(uv), 0.0);
  float fire = g.r, smoke = g.g;

  float fa = smoothstep(0.04, 0.24, fire);
  // Red-orange: a red edge, orange, a pale yellow core. Blue: a deep blue
  // edge, pale blue, a near-white core. The core only where the gas is
  // densest, so the flame is never a white blob.
  float t1 = smoothstep(0.08, 0.26, fire), t2 = smoothstep(0.30, 0.95, fire);
  vec3 red = mix(mix(vec3(0.90, 0.22, 0.06), vec3(1.0, 0.55, 0.14), t1), vec3(1.0, 0.86, 0.58), t2);
  vec3 blue = mix(mix(vec3(0.05, 0.20, 0.95), vec3(0.25, 0.60, 1.0), t1), vec3(0.78, 0.90, 1.0), t2);
  vec3 fc = mix(red, blue, u_blue);

  float sa = (1.0 - exp(-smoke * 4.2)) * 0.84;
  vec3 sc = u_smoke + u_glow * smoothstep(0.0, 0.22, fire);

  // Fire over smoke. The flame is see-through: it covers under a third of
  // what is behind it and adds its light on top, the way a clean blue
  // flame does (the ground, the hull's shadow and the smoke show through).
  float cover = fa * 0.30;
  vec3 rgb = fc * fa * 0.62 + sc * sa * (1.0 - cover);
  float a = cover + sa * (1.0 - cover);
  // The grid has an edge and the smoke does not: what is left behind thins
  // away before it gets there, never cut off along a straight line.
  float rim = min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y));
  float keep = smoothstep(0.0, 0.16, rim);
  rgb *= keep;
  a *= keep;
  if (a < 0.004) discard;
  fragColor = vec4(rgb, a);      // premultiplied
}
)";

// The dark: under the ground, and over the land by night (see "Dark caves,
// and flares" and "Dark nights", with drawDark).
static const char* kCaveDarkFrag = R"(#version 300 es
precision highp float;
uniform vec2 u_resolution;
uniform vec2 u_viewFocus;
uniform vec2 u_screenCenter;
uniform float u_viewScale;
uniform float u_viewRotation;
uniform vec2 u_center;          // the world's center
uniform float u_angle0;         // the view's middle angle (degrees)...
uniform float u_span;           // ...and the half-span the samples cover
const int SAMPLES = 64;
uniform float u_surf[SAMPLES];  // the ground line's radius across that span
uniform float u_dark;           // 0 (on the surface) .. 1 (down a hole)
uniform float u_night;          // how dark night is in this pass (0 = it lays none)
uniform vec2 u_toSun;           // from the world's center toward its star (unit)
uniform vec2 u_nightEdge;       // the sun's height where the dark is full, and where it begins
// Night falls on the land: on what the caller's stencil marks as standing on
// it (u_land = 0: all of the pass is that), and on the ground itself, which
// is measured here as the body pass draws it (u_land = 1), so its edge
// against the sky is as smooth as the ground's own.
uniform float u_land;
uniform sampler2D u_terrainTex; // terrain radius per angle (one row per planet)
uniform int u_row;              // ...this world's row of it
uniform sampler2D u_fieldTex;   // the live density grid (the body pass's)
uniform float u_fieldOn;        // 1 = that grid is this world's
uniform vec2 u_fieldOrigin;
uniform float u_fieldCell;
uniform vec2 u_fieldSize;
const int MAX_LIGHTS = 32;
uniform vec4 u_light[MAX_LIGHTS];   // xy, radius, strength
uniform vec3 u_lightCol[MAX_LIGHTS];
uniform vec2 u_lightAim[MAX_LIGHTS];  // which way it throws its light, times how much (0 = all round)
uniform int u_lightCount;
out vec4 fragColor;

void main() {
  vec2 pixel = vec2(gl_FragCoord.x, u_resolution.y - gl_FragCoord.y);
  vec2 centered = pixel - u_screenCenter;
  float c = cos(-u_viewRotation), s = sin(-u_viewRotation);
  vec2 unrot = vec2(c * centered.x - s * centered.y, s * centered.x + c * centered.y);
  vec2 world = unrot / u_viewScale + u_viewFocus;

  vec2 d = world - u_center;
  float r = length(d);
  float ang = degrees(atan(d.y, d.x));
  float rel = mod(ang - u_angle0 + 540.0, 360.0) - 180.0;
  float x = clamp((rel + u_span) / (2.0 * u_span), 0.0, 1.0) * float(SAMPLES - 1);
  int i0 = int(floor(x));
  int i1 = min(i0 + 1, SAMPLES - 1);
  float surf = mix(u_surf[i0], u_surf[i1], fract(x));
  float depth = surf - r;
  // The first stretch under the ground line is the ground in front of the
  // walker and the mouth of the hole: it darkens from there down.
  float dark = u_dark * smoothstep(14.0, 120.0, depth);
  // Night: over all of it, the ground and what stands on it (the caller's
  // stencil keeps this pass off the sky), where the sun is under the
  // horizon: coming on through dusk.
  if (u_night > 0.0) {
    vec2 outward = d / max(r, 1.0);
    float night = u_night * (1.0 - smoothstep(u_nightEdge.x, u_nightEdge.y, dot(outward, u_toSun)));
    if (u_land > 0.5 && night > 0.0) {
      // How much of this pixel is the ground (kBodyFrag's own coverage: the
      // rock across its anti-aliased edge, and anything under the outline).
      float a360 = ang < 0.0 ? ang + 360.0 : ang;
      int n = textureSize(u_terrainTex, 0).x;
      float fidx = a360 / 360.0 * float(n);
      int t0 = int(fidx) % n;
      int t1 = (t0 + 1) % n;
      float surfaceR = mix(texelFetch(u_terrainTex, ivec2(t0, u_row), 0).r,
                           texelFetch(u_terrainTex, ivec2(t1, u_row), 0).r, fract(fidx));
      float aaw = max(1.5 / u_viewScale, 0.0001);
      float terrain = surfaceR - r;
      if (u_fieldOn > 0.5)
        terrain = texture(u_fieldTex, ((world - u_fieldOrigin) / u_fieldCell + 0.5) / u_fieldSize).r;
      float rock = clamp(terrain / aaw + 0.5, 0.0, 1.0);
      // (From a little under the outline, not at it: the outline has fine
      // bumps the grid has not, and they showed as teeth along the horizon.)
      float below = 1.0 - smoothstep(surfaceR - u_fieldCell - 3.0, surfaceR - 3.0, r);
      night *= clamp(rock + below * (1.0 - rock), 0.0, 1.0);
    }
    dark = max(dark, night);
  }
  if (dark <= 0.002) discard;

  // How much light gets here, and what colour it is.
  float lit = 0.0;
  vec3 tint = vec3(0.0);
  for (int k = 0; k < MAX_LIGHTS; k++) {
    if (k >= u_lightCount) break;
    vec2 ld = world - u_light[k].xy;
    float dist = length(ld);
    // A light that is aimed reaches further that way and less far behind.
    float rr = u_light[k].z * (1.0 + dot(ld, u_lightAim[k]) / max(dist, 0.001));
    // Brightest at the light, falling off smoothly all the way out.
    float t = 1.0 - clamp(dist / rr, 0.0, 1.0);
    float f = u_light[k].w * t * t * (3.0 - 2.0 * t);
    lit += f;
    tint += u_lightCol[k] * f;
  }
  lit = clamp(lit, 0.0, 1.0);
  tint /= max(1.0, dot(tint, vec3(0.34)) * 2.5);

  // Near-black blue where nothing reaches; a touch of each light's colour
  // where it does (the light itself is the world as drawn, let through).
  float a = dark * (1.0 - lit) * 0.97;
  vec3 rgb = vec3(0.010, 0.012, 0.022) * a + tint * dark * 0.16;
  fragColor = vec4(rgb, a);
}
)";

static const char* kWaterFrag = R"(#version 300 es
precision highp float;
#define MAX_PLANETS 10
uniform vec2 u_resolution;
uniform vec2 u_viewFocus;
uniform vec2 u_screenCenter;
uniform float u_viewScale;
uniform float u_viewRotation;
uniform int u_planetCount;
uniform vec2 u_planetPos[MAX_PLANETS];
uniform float u_seaR[MAX_PLANETS];      // radius of the water's surface (0 = a dry world)
uniform vec3 u_water[MAX_PLANETS];      // the shallows
uniform vec3 u_waterDeep[MAX_PLANETS];  // deep water
uniform vec3 u_waterTop[MAX_PLANETS];   // the far surface: paler, toward the sky's haze
uniform vec2 u_sunPos;
uniform float u_time;
uniform int u_mode;             // 0 = the water, behind the crust; 1 = in front of the walking line; 2 = over the bed in front
uniform float u_stripBottom;    // how far below the terrain line the front strip of ground reaches
uniform int u_activeField;      // planet whose density grid / carve window are bound (-1 = none)
uniform sampler2D u_terrainTex; // terrain radius per angle (one row per planet)
uniform sampler2D u_fieldTex;   // R16F corner density grid
uniform sampler2D u_carveTex;   // R16F: signed distance to dug space
uniform sampler2D u_wetTex;     // R8: 1 where the water has got into dug space
uniform vec2 u_carveOrigin;
uniform float u_carveCell;
uniform float u_carveSize;      // samples per side; 0 = no carve window
uniform vec2 u_fieldOrigin;
uniform float u_fieldCell;
uniform vec2 u_fieldSize;
uniform float u_walkDrop;       // the walking line is drawn this far below the terrain line
uniform float u_tint;           // how strongly what is under water takes its color
out vec4 fragColor;
)" LIGHT_GLSL R"(

float terrainRadius(vec2 outward, int row) {
  float ang = degrees(atan(outward.y, outward.x));
  if (ang < 0.0) ang += 360.0;
  int n = textureSize(u_terrainTex, 0).x;
  float fidx = ang / 360.0 * float(n);
  int i0 = int(fidx) % n;
  int i1 = (i0 + 1) % n;
  float frac = fract(fidx);
  return mix(texelFetch(u_terrainTex, ivec2(i0, row), 0).r,
             texelFetch(u_terrainTex, ivec2(i1, row), 0).r, frac);
}

float fieldDensity(vec2 world) {
  vec2 uv = ((world - u_fieldOrigin) / u_fieldCell + 0.5) / u_fieldSize;
  return texture(u_fieldTex, uv).r;
}

// Signed distance to dug space, and whether the water has got into it there.
// Nothing dug (and nothing flooded) outside the carve window.
float carveDist(vec2 world) {
  if (u_carveSize < 1.0) return 1.0e4;
  vec2 g = (world - u_carveOrigin) / u_carveCell;
  if (g.x < 0.0 || g.y < 0.0 || g.x > u_carveSize - 1.0 || g.y > u_carveSize - 1.0) return 1.0e4;
  return texture(u_carveTex, (g + 0.5) / u_carveSize).r;
}
float wetMask(vec2 world) {
  if (u_carveSize < 1.0) return 0.0;
  vec2 g = (world - u_carveOrigin) / u_carveCell;
  if (g.x < 0.0 || g.y < 0.0 || g.x > u_carveSize - 1.0 || g.y > u_carveSize - 1.0) return 0.0;
  return texture(u_wetTex, (g + 0.5) / u_carveSize).r;
}

float hash1(float n) { return fract(sin(n * 12.9898) * 43758.5453); }

// The water's own color a given depth below its surface: three flat fields —
// the shallows, a middle tone from a couple of body heights down, and deep
// water well below that — the lines between them wandering a little. A pond
// is all shallows; only a sea shows all three.
vec3 waterTone(int i, float depth, float along, float aaw) {
  float wander = 9.0 * sin(along * 0.0110) + 6.0 * sin(along * 0.0270 + 1.7);
  float mid = smoothstep(-aaw, aaw, depth - (90.0 + wander));
  float deep = smoothstep(-aaw, aaw, depth - (215.0 - wander * 1.4));
  return mix(u_water[i], u_waterDeep[i], 0.5 * mid + 0.5 * deep);
}

// Short pale strokes lying on the far strip of the surface, drifting slowly and
// coming and going: the light catching the swell. Two rows of them.
float glints(float along, float depth, float t, float aaw) {
  float g = 0.0;
  for (int k = 0; k < 2; k++) {
    float row = k == 0 ? 4.0 : 8.6;
    float cell = k == 0 ? 61.0 : 89.0;
    float x = along + t * (k == 0 ? 2.1 : -1.5);
    float id = floor(x / cell);
    float h = hash1(id + float(k) * 17.0);
    float len = 6.0 + 11.0 * hash1(id * 1.7 + 3.1);
    float c = (id + 0.25 + 0.5 * h) * cell;
    float inX = 1.0 - smoothstep(len * 0.5 - aaw, len * 0.5 + aaw, abs(x - c));
    float inY = 1.0 - smoothstep(0.55, 0.55 + aaw, abs(depth - row));
    float on = step(0.42, h) * smoothstep(-0.2, 0.6, sin(t * 0.33 + h * 40.0));
    g = max(g, inX * inY * on);
  }
  return g;
}

void main() {
  vec2 pixel = vec2(gl_FragCoord.x, u_resolution.y - gl_FragCoord.y);
  vec2 centered = pixel - u_screenCenter;
  float c = cos(-u_viewRotation), s = sin(-u_viewRotation);
  vec2 unrot = vec2(c * centered.x - s * centered.y, s * centered.x + c * centered.y);
  vec2 world = unrot / u_viewScale + u_viewFocus;
  float aaw = max(1.5 / u_viewScale, 0.0001);
  // The fine things (swell, glints, the line where the surface meets the
  // walking line) only exist up close; they melt away as the camera pulls out.
  float detail = 1.0 - smoothstep(1.2, 3.5, aaw);

  vec3 accumCol = vec3(0.0);
  float accumA = 0.0;
  for (int i = 0; i < MAX_PLANETS; i++) {
    if (i >= u_planetCount) break;
    float seaR = u_seaR[i];
    if (seaR <= 0.0) continue;
    if (u_mode != 0 && i != u_activeField) continue;
    vec2 d = world - u_planetPos[i];
    float dist = length(d);
    if (dist > seaR + 4.0 + aaw) continue;
    vec2 outward = d / max(dist, 0.0001);
    float along = atan(outward.y, outward.x) * seaR;
    // A slow swell on the surface: a unit or two, long and lazy.
    float swell = (1.1 * sin(along * 0.041 + u_time * 0.30) + 0.6 * sin(along * 0.097 - u_time * 0.47)) * detail;
    float top = seaR + swell;
    vec2 toSun = normalize(u_sunPos - u_planetPos[i]);
    vec3 light = groundLight(i, dot(outward, toSun));

    if (u_mode == 0) {
      float depth = top - dist;
      if (depth < -aaw) continue;
      // Well inside the rock the crust covers it anyway.
      if (dist < terrainRadius(outward, i) - 40.0 - 4.0 * aaw) continue;
      float cov = clamp(depth / aaw + 0.5, 0.0, 1.0);
      vec3 col = waterTone(i, depth, along, aaw);
      // The far strip of the surface, from its far edge to the walking line.
      float strip = 1.0 - smoothstep(u_walkDrop - aaw, u_walkDrop + aaw, depth);
      col = mix(col, u_waterTop[i], strip);
      col = mix(col, min(u_waterTop[i] * 1.22 + 0.05, vec3(1.0)), glints(along, depth, u_time, aaw) * detail * 0.85);
      col *= light;
      accumCol += col * cov * (1.0 - accumA);
      accumA += cov * (1.0 - accumA);
    } else if (u_mode == 2) {
      float surfaceR = terrainRadius(outward, i);
      float over = top - surfaceR;                // the water standing on the bed in this column
      float under = surfaceR - dist;              // how far below the terrain line this pixel is
      if (over <= 0.0 || under < u_walkDrop - 2.0 * aaw || under > u_stripBottom + 8.0) continue;
      // Only where the walking plane is ground (rock, or a hole in it): the
      // open water above the bed was laid over by mode 1.
      vec2 P = world + outward * u_walkDrop;
      float ground = clamp(fieldDensity(P) / aaw + 0.5, 0.0, 1.0);
      float strip = 1.0 - smoothstep(u_stripBottom - 7.0, u_stripBottom + 7.0, under);
      float a = u_tint * ground * strip * smoothstep(0.0, 28.0, over);
      if (a <= 0.0) continue;
      vec3 col = waterTone(i, over, along, aaw) * light;
      accumCol += col * a * (1.0 - accumA);
      accumA += a * (1.0 - accumA);
    } else {
      // The point of the walking plane shown at this pixel.
      vec2 P = world + outward * u_walkDrop;
      float depthP = top - (dist + u_walkDrop);
      if (depthP < -aaw) continue;
      float tP = fieldDensity(P);
      float cP = carveDist(P);
      // Open above the ground: the sea itself. Dug out of the rock: water only
      // where it has got in.
      float open = clamp(-tP / aaw + 0.5, 0.0, 1.0);
      float dug = clamp(tP / aaw + 0.5, 0.0, 1.0) * (1.0 - clamp(cP / aaw + 0.5, 0.0, 1.0));
      float flooded = dug * smoothstep(0.30, 0.60, wetMask(P));
      float inWater = clamp(open + flooded, 0.0, 1.0) * clamp(depthP / aaw + 0.5, 0.0, 1.0);
      if (inWater <= 0.0) continue;
      // In a flooded hole there is no water behind what you see, only the
      // hole's back wall: lay it on thicker there so it still reads as water,
      // and in ONE tone whatever the depth — a tone line across a narrow
      // shaft reads as a second water surface part-way down it.
      float inHole = flooded / max(open + flooded, 0.0001);
      vec3 col = mix(waterTone(i, depthP + u_walkDrop, along, aaw),
                     mix(u_water[i], u_waterDeep[i], 0.35), inHole);
      float a = u_tint * mix(1.0, 1.45, inHole);
      // Where the surface meets the walking line: a thin pale line, across
      // whatever stands in the water.
      float line = (1.0 - smoothstep(1.3, 1.3 + aaw, depthP)) * detail;
      col = mix(col, u_waterTop[i] * 1.10, line);
      a = mix(min(a, 0.92), 0.80, line) * inWater;
      col *= light;
      accumCol += col * a * (1.0 - accumA);
      accumA += a * (1.0 - accumA);
    }
  }
  if (accumA <= 0.0) discard;           // (no water here: leave the pixel alone altogether)
  fragColor = vec4(accumCol, accumA);   // premultiplied "over"
}
)";

// ============================================================================
// Camera / view — ports updateView() from sketch.js: altitude-based framing,
// velocity-predictive follow, and an auto-roll that keeps gravity pointing
// screen-down so you stay upright wherever you are on the planet.
// ============================================================================
struct View {
    float focusX = 0, focusY = 0;
    float scale = 1.0f;
    float rotation = 0.0f; // degrees
    float userZoom = 1.0f;

    static constexpr float ZOOM_EASE = 0.08f;
    static constexpr float FOLLOW_EASE = 0.18f;
    static constexpr float ROLL_EASE = 0.08f;
    // GROUND_ZOOM / FRAMING are live-tunable in gDebug (cameraGroundZoom / cameraFraming).

    // Manual zoom layered on top of the automatic framing (scroll wheel / keys).
    // The floor is deep so you can pull out far enough to see neighboring
    // bodies from the surface — this is an exploration game now.
    static constexpr float USER_ZOOM_MIN = 0.05f;
    static constexpr float USER_ZOOM_MAX = 4.0f;
    static constexpr float USER_ZOOM_SENSITIVITY = 0.0015f;  // per wheel delta unit
    static constexpr float USER_ZOOM_KEY_RATE = 0.04f;       // per frame, keys held

    // world -> clip (-1..1), +y down on screen (matches p5).
    Mat3 matrix(int w, int h) const {
        Mat3 proj = Mat3::translation(-1.0f, 1.0f) * Mat3::scaling(2.0f / w, -2.0f / h);
        Mat3 center = Mat3::translation(w * 0.5f, h * 0.5f);
        Mat3 rot = Mat3::rotation(rotation);
        Mat3 sc = Mat3::scaling(scale, scale);
        Mat3 foc = Mat3::translation(-focusX, -focusY);
        return proj * center * rot * sc * foc;
    }
};

enum GameState { PLAYING = 0, LANDED = 1, CRASHED = 2 };

// Charms (docs/gameplay.md, *Chests and charms*): found in the caves' chests
// and worn two at a time. Each changes how one thing you already do works.
// What the page says of each is in shell.html (CHARMS), in this order.
// (A charm is a GALAXY STONE in everything the player reads: the user,
// 2026-12-03, "Let's not call them charms. Let's call them galaxy stones".
// The code still says charm.)
namespace Charm {
enum Id { LANTERN = 0, LEECH, SPINES, LONG_EDGE, SOFT_TREAD, UPDRAFT, COOLANT, DEEP_BREATH, COUNT };
constexpr int SLOTS = 2;
constexpr float LANTERN_REACH = 2.2f;   // the suit lamp underground: this many times as far...
constexpr float LANTERN_BRIGHT = 0.6f;  // ...and this bright at your feet (0..1; it is next to nothing without)
constexpr int LEECH_KILLS = 3;          // every third kill gives a hit back
constexpr float EDGE_REACH = 1.35f;     // the blade: this many times as long
constexpr float TREAD_WAKE = 0.42f;     // bats wake at this share of the usual distance...
constexpr float TREAD_CRAWLERS = 1.8f;  // ...and crawlers take this many times as long to come up
constexpr float COOL_HEAT = 0.6f;       // digging heats the beam this much as fast...
constexpr float COOL_TIME = 0.5f;       // ...and cools in this share of the time
constexpr float BREATH = 2.0f;          // carbon is this many times the air
// How rare a stone is (the user, 2026-12-03: "We should add rarity to the
// stones if we can"): which chests can hold it (chestTier), and the rim it
// is drawn with. Three common, three rare, two legendary.
enum Rarity { COMMON = 0, RARE, LEGENDARY, RARITIES };
struct Def { const char* name; const char* does; float r, g, b; int rarity; };
inline const Def& def(int id) {
    static const Def table[COUNT] = {
        {"Lantern", "Your suit lamp lights the cave round you: far brighter, and twice as far", 1.00f, 0.85f, 0.54f, COMMON},
        {"Leech", "A kill gives a little of your suit back", 1.00f, 0.42f, 0.48f, RARE},
        {"Spines", "Whatever bites you is cut and thrown back", 0.79f, 0.64f, 1.00f, LEGENDARY},
        {"Long edge", "Your blade is a third longer", 0.91f, 0.96f, 1.00f, RARE},
        {"Soft tread", "Bats sleep on until you are close, and fewer crawlers come", 0.62f, 0.84f, 0.75f, COMMON},
        {"Updraft", "A second jump in mid-air", 0.56f, 0.85f, 1.00f, LEGENDARY},
        {"Coolant", "The beam digs longer before it overheats, and cools twice as fast", 0.50f, 1.00f, 0.88f, RARE},
        {"Deep breath", "Carbon gives twice the air", 0.61f, 0.89f, 0.48f, COMMON},
    };
    return table[id >= 0 && id < COUNT ? id : 0];
}
// The rim a stone of that rarity has (a common one has none: its own dark edge).
inline const float* rim(int rarity) {
    static const float table[RARITIES][3] = {{0.10f, 0.09f, 0.16f}, {0.44f, 0.72f, 1.00f}, {1.00f, 0.76f, 0.30f}};
    return table[rarity >= 0 && rarity < RARITIES ? rarity : 0];
}
}  // namespace Charm

struct App {
    Renderer2D renderer;
    // The solar system. planets[sunIdx] is the star; planets[homeIdx] is the
    // cow world the run starts on. dominantIdx is the body with the strongest
    // pull at the ship (drives camera/contact/beam); activeFieldIdx is the one
    // planet whose destructible field is currently live (lazy).
    std::vector<Planet> planets;
    StarSystem system;              // seed + star name + indices of the generated system
    int sunIdx = 0;
    int homeIdx = 1;
    int dominantIdx = 1;
    int activeFieldIdx = -1;
    int stuckIdx = 1;               // body a landed / wrecked ship rides along with
    Lander lander;
    View view;
    GameState state = PLAYING;

    std::vector<Cow> cows;
    int cargo = 0;

    Astronaut astronaut;
    bool spacewalking  = false;
    bool prevExitKey   = false;

    std::vector<Vec2> trajectory;   // reused coast-path buffer
    Lander::Encounter encounter;    // closest pass to another world on that path

    // Navigation overlay (orbit rings, body markers, DOM name labels): fades
    // in whenever the view is zoomed far enough out that worlds are specks.
    // M frames the whole system.
    bool mapMode = false;
    bool prevMapKey = false;
    float navAlpha = 0.0f;
    bool navLabelsShown = false;
    int navHudKey = -1;             // change detector for the DOM nav readout
    std::string labelBuf;

    // Sun-angle override bookkeeping: lets a pin being engaged / moved /
    // released carry the player along with the world instead of stranding them.
    int prevPinIdx = -1;
    float prevSunOverride = -5.0f;

    // The beam (on foot): what it is taking, where it ends, and the
    // loose bits it throws off. Particles are stored relative to the center of
    // the world you're on, so they ride its orbit with everything else.
    struct Particle {
        Vec2 local, vel;
        float life, maxLife, size;
        float r, g, b;
        int mode;                   // 0 spark, 1 harvested bit flying to the player, 2 ember (falls), 3 smoke (rises, spreads),
                                    // 4 water droplet (falls), 5 bubble (rises to the surface), 6 ripple ring on the water,
                                    // 7 clod of earth (falls; drawn solid, not glowing)
    };
    std::vector<Particle> particles;
    // What is in your hand (Q swaps them, 1 / 2 pick): the beam, which takes
    // plants / rocks / crystals / ore and digs into the ground (updateLaser),
    // and the blade, for what attacks you. Both on the mouse button.
    // (The beam was two tools until 2026-12-06, the collector and the drill
    // beam: the code's "laser" is its collecting, its "cutter" its digging,
    // and the traders' Collector and Drill beam upgrades are those two.)
    int toolMode = 0;               // 0 = the beam, 1 = the blade
    bool building = false;          // Dirt in hand (the item bar's last slot): the fire button builds (updateBuild)
    int dirt = 0;                   // loads of dirt the beam has dug, to build with (DIRT_MAX)
    bool dirtEver = false;          // ever had any: the Dirt slot is on the bar from then on
    float buildTimer = 0.0f;        // seconds since the last ball was put down, while held
    bool buildShow = false;         // the build ring: showing, where (a world point, as drawn), and whether it would go
    Vec2 buildAt;
    bool buildOk = false;
    float buildNoticeIn = 0.0f;     // (a "why not" said now and then, not every frame)
    // Shut in (updateSeal): the open space you stand in is closed all round
    // by rock or cement. Then nothing of the world outside reaches the suit.
    bool sealed = false;
    int sealVotes = 0;              // (two looks running have to agree before it changes)
    float sealIn = 0.0f;            // (looked at five times a second)
    bool leak = false;              // all but shut: one small gap, here (planet-local), this wide
    Vec2 leakAt;
    float leakGap = 0.0f;
    bool sealTold = false;          // what being sealed in does has been said (this session)
    bool leakTold = false;          // ...and what the gap mark is
    float sealSaidIn = 0.0f;        // (the short "Sealed in" / "open" lines, now and then)
    bool cementHeldTold = false;    // "they can't get through the cement" has been said (this session)
    // The sealed space's back wall (drawSealWall): the part of it that stands
    // above the ground, as rows of grid cells, and how far it has faded in.
    struct SealRun { Vec2 local; int n; };
    struct SealQuad { Vec2 v[4]; };              // (a cell the ground line crosses, cut to it)
    std::vector<SealRun> sealWall;
    std::vector<SealQuad> sealEdge;
    float sealShown = 0.0f;
    const char* buildWhy = "";      // (why not, for the debug dump)
    // Cement in flight (updateBuild): fired from the nozzle, a ball of it
    // set wherever one lands. Planet-local, true (not drawn) positions.
    struct Glob { int planet; Vec2 local, dir, target; float left; float age; };
    std::vector<Glob> globs;
    // (Everyone's beam digs: the starter, upgrades[Trade::Cutter] == 0,
    // overheats after a short burst; the better ones after longer ones —
    // Trade::cutterBurst / cutterCool.)
    bool prevToolKey = false;
    bool prevBarKey[8] = {false};   // 1, 2, 3 ...: the item bar's slots (barUse)
    bool laserCutting = false;      // this frame's beam is digging or burning (for its color)
    int beamPress = 0;              // this press of the beam: 0 = not down, 1 = it began on something to collect
                                    // (and so only collects), 2 = it began on bare ground (and digs)
    int beamOre = -1;               // the clump this press has been taking (not burnt if the pack fills part-way)
    int restOre = -1;               // the clump it cannot take that the beam is resting on, and for how long this
    float restFor = 0.0f;           //   press: it starts to burn it after BURN_WAIT
    float cutTimer = 0.0f;          // time banked toward the next bite
    float cutHeat = 0.0f;           // the cutter's heat, 0..1 (1 = overheated)
    bool cutOverheat = false;       // locked until it has cooled right down
    float cutWarm = 0.0f;           // seconds since it last took heat (it cools once this is past CUT_COOL_DELAY)
    std::string barTold;            // what the item bar was last told (the main loop sends it on a change)
    int cutBites = 0;               // bites taken (paces the smoke)
    // The last few bites, still hot (planet-local, cooling) — the body shader
    // makes the rock around them glow.
    static constexpr int MAX_BURNS = 12;
    struct Burn { Vec2 local; float heat = 0.0f; float radius = 26.0f; };
    Burn burns[MAX_BURNS];
    int burnNext = 0;
    float inHole = 0.0f;            // eased 0..1: the player is down a dug hole
    // Water effects: was the astronaut in the water last frame (for the
    // splash going in), and clocks for their bubbles and ripples and the
    // floating ship's.
    bool wasWet = false;
    float bubbleIn = 0.0f, rippleIn = 0.0f, shipRippleIn = 0.0f;
    int floodedNow = 0;             // samples of dug space the water has just got into (since last looked at)
    bool laserOn = false;
    int laserTarget = -1;           // index into the dominant planet's harvest list (-1 = none)
    int hoverTarget = -1;           // harvestable under the cursor and in range
    int laserProp = -1;             // the same two, for what grows in caves
    int hoverProp = -1;             //   (indices into the dominant planet's caveProps)
    int laserOre = -1;              // ...and for ore that digging has uncovered
    int hoverOre = -1;              //   (indices into the dominant planet's ores)
    int burnOre = -1;               // the clump the beam is held on and cannot take, burning it away
    Vec2 laserEnd;
    float laserDepth = 0.0f;        // near-field depth of whatever the beam ends on
    bool laserHit = false;          // beam ends on something (item or ground), not open sky
    // What the player owns, by item id (items.h has the table): 0 carbon, 1
    // ferrite, then one crystal per world archetype (2 + Planet::archetype) —
    // each kind of world grows its own — then calcite, glowcap, gold; after
    // those materials, the kit (flares). The suit's PACK is small; the
    // ship's HOLD is the bank (docs/gameplay.md, decision 6): boarding empties
    // the pack into it, all but the carbon (that is your air) and the kit.
    // Cows live in the hold's stalls (`cargo`). The icons, the words and the
    // panel live in shell.html.
    static constexpr int ITEM_COUNT = Items::COUNT;
    static constexpr int ITEM_CAVE = 9;         // first of the cave items: calcite, glowcap, gold
    int pack[ITEM_COUNT] = {0};
    int hold[ITEM_COUNT] = {0};
    bool inventoryDirty = true;

    // ---- Progress (docs/gameplay.md) ------------------------------------------
    // What is kept: credits, the equipment (upgrades), the flags that mark the
    // rungs of the ladder climbed, every item ever held (bit per id), the last
    // post traded at (where a rescue sets you down) and how many systems you
    // have jumped through. All of it goes in the save.
    enum Flag : unsigned int {
        F_LANDED = 1u, F_POST = 2u, F_SOLD = 4u, F_MOON = 8u, F_PLANET = 16u, F_JUMPED = 32u,
        F_FUELED = 64u,      // the ship has made fuel from carbon (parked: updateRefinery)
        F_ROOMED = 128u,     // has put a room up
        F_DUG = 256u,        // dug with Drill beam I (the task line's step after it is built)
        F_TALKED = 512u,     // a trader has told you how trading works (the first time at a post)
        F_BLADED = 1024u,    // drew the blade in a cave (the task line's step on the way to calcite)
        F_MENDED = 2048u,    // began with the ship down broken, and the locals have mended it (the task line's steps after)
        F_WALKED = 4096u,    // walked a little on foot (the task line's first steps out of the ship: moveStep)
        F_HOPPED = 8192u,    // jumped (F_JUMPED is the star drive's jump)
        F_JETTED = 16384u,   // flew a little with the jetpack
    };
    unsigned int flags = 0;
    unsigned int everHeld = 0;
    int lastPostPlanet = -1, lastPostIdx = -1;
    int jumps = 0;
    // A new game begins with the ship coming down hard by a trading post,
    // broken, and the locals' price for mending it is the first jobs (see
    // "The ship comes down broken"): 2 = the hull split and the engine dead,
    // 1 = the hull mended (and the blade given) but the engine still dead, 0
    // = it flies. A save from before reads 0.
    int broken = 0;
    Trade::System sys;              // the system's crystals, by role (recipes)
    // The suit's AIR (decision 5; the player reads AIR, the code still says
    // suit): 1 = full. Drains on worlds you cannot breathe on, refills in the
    // ship, at a trader's stall and in a module. Empty, it costs a hit every
    // gDebug.airHurt seconds.
    float suit = 1.0f;
    int suitWarned = 0;             // 0 none, 1 = the 25% warning shown, 2 = out
    float airOut = 0.0f;            // seconds since the last hit for want of air
    // Health: a whole number of hits (the user, 2026-12-04: "We should make a
    // discrete amound of hits until you're dead"). maxHits() when full; at 0
    // you die. Comes back one at a time where the air does.
    int hits = 5;
    float healIn = 0.0f;            // seconds to the next hit coming back
    int xp = 0;                     // experience, from what you have killed (playerLevel; kept as visitor:xp)
    int leechKills = 0;             // kills toward the Leech stone's next hit
    bool prevAirKey = false;
    // The ship making fuel while it is parked (updateRefinery): under way,
    // what it has used and made so far, and when the next piece goes in.
    bool refining = false;
    float refineIn = 0.0f;
    int refineCarbon = 0;
    float refineMade = 0.0f;
    // Time warp in open space (T): 1, 4 or 16 simulation steps a frame.
    int warp = 1;                   // the warp asked for: 1 (off), 4 or 16 frames of the ship's flight a frame
    float warpRate = 1.0f;          // ...and what it is running at now (it eases up and back)
    float warpBank = 0.0f;          // the fraction of a step owed
    bool prevWarpKey = false;
    // The approach autopilot (P, and by itself coming up on a world: see
    // "The approach autopilot").
    int   autoBody = -1;            // the world it is taking the ship into orbit round (-1 = off)
    int   autoSense = 1;            // ...which way round (+1 = turning the way the angles run)
    bool  autoHold = false;         // it has made the orbit (and now keeps it)
    bool  autoRest = false;         // ...and the orbit is good as it is: nothing to burn
    bool  autoBurn = false;         // it wants the engine
    bool  autoKeys = false;         // the steering was already held when it came on: no take-over until it is let go
    int   autoSpent = -1;           // the world it will not come on for again until the ship has been away from it
    bool  prevAutoKey = false;
    float autoTrace[5] = {0, 0, 0, 0, 0};   // (for the dump: the kept orbit where the ship is: place round it, height, velocity out and round; and how far off it the ship is)
    // The scanner (C): clumps of ore near you, shown through the rock for a
    // few seconds. Positions are planet-local, so they ride the orbit.
    struct ScanMark { Vec2 local; int kind; float size; };
    std::vector<ScanMark> scanMarks;
    float scanTime = 0.0f, scanCooldown = 0.0f;
    Vec2 scanFrom;                  // planet-local: where the pulse went out from
    bool prevScanKey = false;
    float herdTimer = 0.0f;         // the home herd grows back, one cow at a time
    // Night crawlers (the hostile creatures that come out after dark), the
    // cave bats (in the natural caves, day or night) and the blade you
    // fight them with. They belong to one world (crawlerPlanet) and are
    // dropped when you leave it. These are the ones this player's game
    // brought out; online they are sent to the others at the world, who see
    // them, can cut them and can be bitten by them (Net: foes).
    std::vector<Crawler> crawlers;
    std::vector<Bat> bats;
    // Sea serpents (serpent.h): one comes for whoever swims in deep water.
    std::vector<Serpent> serpents;
    float serpentIn = 6.0f;         // seconds of swimming before the next one comes
    double serpentBackAt = 0.0;     // the clock (seconds, worldFrames / 60) before which none does: one was just killed
    bool serpentsMet = false;       // the first one has been announced (this session)
    // Roosts whose bat was killed, by roost key (planet * 1e6 + cave prop),
    // and the clock (seconds, worldFrames / 60) when one roosts there again.
    std::unordered_map<int, double> batGone;
    int crawlerPlanet = -1;
    float crawlerSpawnIn = 2.5f;    // seconds until the next one may come up
    bool crawlersMet = false;       // the first one has been announced (this session)
    bool pavingSeen = false;        // ...and the first to give up at a post's paving
    // Wind you can see: strokes in the air near the ground (updateWind / drawWind).
    struct WindStroke {
        bool alive = false;
        float angle = 0, radius = 0;    // where its tail starts: degrees round the world, units from its centre
        float age = 0, life = 1;        // seconds
        float len = 200;                // how far it runs
        float loopAt = -1, loopR = 0;   // where along it it curls once round, and how big (< 0: it does not)
        float amp = 0, ph = 0;          // its slow rise and fall
        float speed = 60;               // how fast the whole stroke is carried downwind, units a second
    };
    static constexpr int MAX_WIND = 28;
    WindStroke wind[MAX_WIND];
    float windOwed = 0.0f;          // strokes due (a fraction builds up)
    double swayClock = 0.0;         // where the plants' movement in the air has got to (radians; see updateSway)
    float swayRate = 0.0f;          // ...and how fast it is running now (radians a second)
    // Rain and snow where the view is (updateWeather): how hard it is coming
    // down there and how much of it is snow, both eased, for the sky's sake.
    float wxFall = 0.0f, wxSnow = 0.0f;
    int wxPlanet = -1;              // the world those are for
    int wxDrawn = 0;                // drops and flakes drawn this frame (debugDump)
    int fishSeen = 0, fishAir = 0;  // fish drawn this frame, and how many of them were out of the water (debugDump)
    float fishNear = -1.0f;         // ...and how near the nearest is to the first thing they keep clear of (-1: none)
    float idleFor = 0.0f;           // seconds stood still on foot (the camera eases back: updateView)
    float idleZoom = 1.0f;          // ...and how far back it has eased (x the usual zoom)
    bool beyondSystem = false;      // the ship is out past the last world (said once each time it goes: updateBeyond)
    float pavedNoticeIn = 0.0f;     // seconds before the cutter says again that paving won't cut
    float hotNoticeIn = 0.0f;       // ...or that it is too hot to cut
    bool hotExplained = false;      // the overheat has been explained once (this session): after that the tool bar shows it
    bool bittenOnce = false;        // ...and the first bite
    bool batsMet = false;           // ...and the first bat waking
    float swordT = -1.0f;           // seconds into the current swing (< 0 = not swinging)
    bool swordQueued = false;       // clicked mid-cut: swing again as soon as it ends
    int swingId = 0;                // numbers each swing: a crawler is hit at most once per swing
    Vec2 swordLocal;                // planet-local point the swing was aimed at
    float swordRest = 9.0f;         // seconds since the last swing ended
    float swordGlow = 0.0f;         // 0..1: the sword's light underground swelling on a cut, eased
    float biteCooldown = 0.0f;      // a moment after a bite in which another can't land
    float hurtFlash = 0.0f;         // 1 -> 0: red at the screen's edges after a bite
    float airTime = 0.0f;           // seconds on foot off the ground (see takeFall)
    float lastLanding = 0.0f;       // the last landing from the air: how hard (units a frame)...
    float lastFall = 0.0f;          // ...and what it cost (hits)
    bool fellOnce = false;          // the first fall that hurt has been explained
    float hitStop = 0.0f;           // seconds the fight freezes on a sword hit (the world goes on)
    float equipHintIn = 0.0f;       // seconds before "equip the sword" may be said again
    // Chests and charms (see "Chests and charms", below). The chests
    // themselves are the worlds' (Planet::chests); which of them you have
    // opened, and the charms you found in them, are yours: the page keeps
    // them beside the save ('visitor:charms').
    unsigned int charmsOwned = 0;               // a bit per Charm::Id
    int charmSlot[Charm::SLOTS] = {-1, -1};     // the ones worn (-1 = an empty slot)
    std::vector<int> chestsOpen;                // opened in this system: planet * 1000 + chest
    int chestsEver = 0;                         // ...and how many anywhere (the first always holds a charm)
    int nearChest = -1;                         // the shut chest in reach (the dominant world's), or -1
    struct ChestFx {                            // the one being opened
        int planet = -1, idx = -1;
        float t = -1.0f;                        // seconds since it was opened (< 0 = none)
        bool given = false;                     // the lid is up: what was in it is yours
        int charm = -1, credits = 0, item = -1, count = 0;
    } chestFx;
    std::string charmsTold;                     // what the page was last told of them
    int airJumps = 0;                           // jumps made since leaving the ground (Charm::UPDRAFT)
    bool prevUpKey = false;                     // the jump key, last frame (a second jump is a fresh press)
    float walkedT = 0.0f, jettedT = 0.0f;       // seconds walked / on the jetpack, toward F_WALKED / F_JETTED
    // The front door: the simulation waits while the title screen is up.
    bool titleOpen = true;
    bool hasSave = false;           // a save for this system was found at start
    // The jump: the drive spooling up (seconds; < 0 = not jumping), and the
    // star it is taking you to (a seed: the galaxy map picks it).
    float jumpTime = -1.0f;
    unsigned int jumpTarget = 0;
    bool prevJumpKey = false;
    // Naming worlds (docs/universe.md): the body just offered for a name (the
    // "Discovered" banner says N), and until when (seconds of play) the offer
    // stands; -1 = none.
    int nameOffer = -1;
    float nameOfferUntil = 0.0f;
    float playTime = 0.0f;          // seconds played this session (real time)
    bool prevNameKey = false;
    std::string objectiveShown;     // the HUD's objective line, as last sent
    // Multiplayer (Net, below): in a shared system's room, my id there, and
    // the system's clock in frame-units — the orbits are computed from it
    // (Planet::advanceTo). Alone, it simply counts up.
    bool online = false;
    int netId = -1;
    double worldFrames = 0.0;
    // Trading with the locals (Outposts, Trade): what you have been paid, the
    // upgrades bought with it (levels, by Trade::Upgrade), the post whose
    // trade panel is open and the one whose trader is in reach right now
    // (both index the dominant world's outposts; -1 = none).
    int credits = 0;
    bool creditsDirty = true;
    int upgrades[Trade::UPGRADES] = {0};
    int tradePost = -1;
    int nearPost = -1;
    std::string promptShown;        // what E does here (hint | verb | who), as last sent to the page
    int traderHudKey = -2;          // change detector for the HUD's nearest-trader readout
    unsigned int fxSeed = 2463534242u;

    float camAlt = 0.0f;            // eased altitude above the local ground (camera + foreground)
    float camGround = 0.0f;         // radius of that ground (averaged terrain under the player)
    // The world the view is turned to (its pull is screen-down), and the slow
    // swing the view makes when a ship in flight comes to another (updateView).
    int camBody = -1;
    float rollShown = 0.0f;         // the roll updateView last set (anything else there = set from outside)
    float rollSwing = 0.0f;         // degrees the view had still to turn when it was handed over...
    float rollSwingT = 0.0f;        // ...seconds since then...
    float rollSwingLen = 0.0f;      // ...and how long the swing takes (0 = none)
    PerlinNoise fgNoise{90210};     // silhouette of the near framing planes

    struct Star { float x, y, size, brightness; };
    std::vector<Star> stars;

    // Drifting atmospheric dust/spore motes at several parallax depth planes.
    // base clip pos + a depth (near planes move more), a sway phase, and size.
    struct Mote { float x, y, depth, phase, size; };
    std::vector<Mote> motes;

    // Occasional shooting star: a single light point travelling A->B on a far
    // background plane (drifts slightly with the ship), leaving a streak built
    // from its own recent positions that fades out behind it.
    struct ShootingStar {
        bool active = false;
        Vec2 head;           // current point, clip space
        Vec2 vel;            // clip space per second
        float life = 0.0f;   // seconds since spawn
        float maxLife = 1.0f;
        float timer = 3.0f;  // seconds until next spawn
        Vec2 spawnFocus;     // ship pos at spawn (for parallax drift)
        struct Tp { Vec2 p; float age; };
        std::vector<Tp> trail;   // recent head positions, oldest first
    } shootingStar;

    // Fullscreen shader passes (planet body, atmosphere, clouds).
    GLuint atmoProgram = 0;
    GLuint cloudProgram = 0;
    GLuint bodyProgram = 0;         // planet body: SDF fill + material + terminator
    GLuint fsVao = 0, fsVbo = 0;
    GLuint terrainTex = 0;          // R32F, one row per planet: terrain radius per angle
    int terrainN = 2048;            // its width (entries around the planet)
    GLuint fieldTex = 0;            // R16F mirror of the TerrainField corner grid
    GLuint carveTex = 0;            // R16F mirror of the active planet's CarveMap window
    GLuint fillTex = 0;             // R16F: its built dirt (CarveMap: Fill), the same window
    GLuint waterProgram = 0;        // water: behind the crust, and in front of the walker
    GLuint wetTex = 0;              // R8 mirror of that window's flooded samples

    // The ship's exhaust, as a fluid (updatePlume / drawPlumePass).
    Plume plume;
    GLuint plumeProgram = 0;
    GLuint plumeTex = 0;            // RG16F: fire and smoke in each of its cells
    int plumePlanet = -1;           // the world its grid is tied to
    Vec2 plumeNozzle;               // where the nozzle was last frame (planet-relative)...
    bool plumeNozzleSet = false;    // ...if the engine was burning then
    bool plumeGround = false;       // some of its cells are marked as ground
    int plumeMaskAge = 0;           // frames since the ground under it was last looked at

    // Dark caves and flares (updateFlares / drawDark). The flares you
    // carry are an item (pack[Items::FLARE]; traders make them, the item bar
    // throws one). `thrown`: the ones burning, planet-relative, on the world
    // they were thrown on.
    struct Flare { int planet; Vec2 local, vel; float life; bool resting = false; float seed; };
    std::vector<Flare> thrown;
    bool prevFlareKey = false;
    bool darkHinted = false;        // said once a session: it's dark, flares help
    bool nightHinted = false;       // ...and the same for the first night out on foot
    float nightShown = 0.0f;        // how dark night is where the player is, as last drawn (0..1)
    // Rooms (see "Rooms", below). The rooms themselves are the worlds'
    // (Planet::rooms), like the tunnels.
    bool placing = false;           // a room is in hand: the pointer shows where it would go, and a click puts it up
    bool prevPlaceDown = true;      // (the button, last frame)
    Planet::Room ghost;             // ...where it would go, this frame
    bool ghostOn = false, ghostOk = false;
    std::string ghostWhy;           // ...and why not, if it may not
    int inRoom = -1;                // the room you are standing in (the dominant world's rooms), or -1
    // The ladder between stacked rooms (pollInputAstronaut, climbLadder).
    int climb = 0;                  // +1 going up it, -1 down, this frame
    bool hanging = false;           // holding on to it, part-way
    bool noJump = false;            // up is still held from a climb: it is not a jump when you get there
    // Wedged (pullFree): where the figure was when it last got anywhere,
    // and how long it has been trying to move since without doing so.
    Vec2 stuckAt;
    float stuckFor = 0.0f;
    double roomNoted = 0;           // the stranger's room last said to be one (its id)
    bool tornTold = false;          // "they are tearing at it" has been said (this session)
    // What you keep in your rooms, by item: one store for each world of
    // this system, opened from any room of yours there.
    std::vector<std::array<int, Items::MATERIALS>> stores;
    std::string roomLabels;         // the rooms' name tags, as last sent to the page
    int myHue = 160;                // my colour (my rooms are trimmed in it)
    int homeHudKey = -2;            // change detector for the HUD's nearest-room readout
    // The touch pad's two sticks (updateAimStick, pollInputAstronaut).
    bool aimStick = false;          // the right stick is pointing the hand tool this frame
    bool aimFiring = false;         // ...and is pushed far enough to fire it
    Vec2 aimDir;                    // which way it points, in the world (unit length)
    Vec2 aimMark;                   // where its mark is drawn: what the tool would reach (world)
    float stickAir = 0.0f;          // frames the left stick has been held up off the ground (then: jetpack)
    GLuint caveDarkProgram = 0;
    float jetGlow = 0.0f;   // the jetpack's light underground, eased 0..1
    float fetchT = 0.0f;    // seconds left of the ship being lowered beside a post (tradeFetchShip)
    double plumeMs[3] = {0, 0, 0};  // dev: ms spent stepping it, ms drawing it, frames it was live (debugDump)

    // Previous-frame key states for edge-triggered actions (lift off / restart).
    bool prevThrustKey = false;
    bool prevRestartKey = false;

    double startTime = 0;
    double lastFrameTime = 0;
    int width = 800;
    int height = 600;
};

static App app;
// Experience and levels (the user, 2026-12-05: "Let's add xp that you earn
// after defeating an enemy and then players can level up"). Every kill is
// worth XP_*; the level comes from the total, LEVEL_STEP x 1, x 2, x 3 ...
// more for each one after the first (50, 150, 300, ... 2,250 for level 10),
// and each level is one more hit of health. Kept beside the save (saveXp),
// so a new game starts at level 1; dying costs none of it.
static constexpr int XP_CRAWLER = 10, XP_BAT = 5, XP_SERPENT = 30;
static constexpr int LEVEL_STEP = 25, MAX_LEVEL = 10;
static int xpFor(int level) { return LEVEL_STEP * level * (level - 1); }   // total XP that level takes
static int playerLevel() {
    int l = 1;
    while (l < MAX_LEVEL && app.xp >= xpFor(l + 1)) l++;
    return l;
}
// Hits when full (Health): one more a level. Armor, when there is armor, adds to it.
static int maxHits() { return std::clamp((int)lroundf(gDebug.hits) + playerLevel() - 1, 1, 20); }

// Is this charm worn?
static bool wears(int charm) {
    for (int s = 0; s < Charm::SLOTS; s++)
        if (app.charmSlot[s] == charm) return true;
    return false;
}

static Planet& homePlanet() { return app.planets[app.homeIdx]; }
static Planet& dominantPlanet() { return app.planets[app.dominantIdx]; }

static_assert(Trade::ITEMS == Items::MATERIALS, "Trade prices cover every material");

// Body with the strongest pull at a point (the one you're "at"). The sun is
// excluded: nothing lands there, and the camera should never frame against it.
static int dominantBody(Vec2 p) {
    int best = app.homeIdx;
    float bestG = -1.0f;
    for (int i = 0; i < (int)app.planets.size(); i++) {
        const Planet& pl = app.planets[i];
        if (pl.isSun) continue;
        float dx = pl.center.x - p.x, dy = pl.center.y - p.y;
        float distSq = dx * dx + dy * dy;
        if (distSq < 1.0f) distSq = 1.0f;
        float g = pl.gravity / distSq;
        if (g > bestG) { bestG = g; best = i; }
    }
    return best;
}

// The point the camera and all the surface dressing key off: the astronaut
// when on foot, the ship otherwise.
static Vec2 playerPos() { return app.spacewalking ? app.astronaut.pos : app.lander.pos; }
// How far the system reaches from its star: the farthest any world is from
// it now, atmosphere and all.
static float systemReach() {
    Vec2 sun = app.planets[app.sunIdx].center;
    float reach = 1.0f;
    for (const Planet& p : app.planets)
        reach = std::max(reach, dist(p.center.x, p.center.y, sun.x, sun.y) + p.atmosphereOuterRadius());
    return reach;
}

static float smoothstepf(float e0, float e1, float x) {
    float t = (x - e0) / (e1 - e0);
    t = t < 0 ? 0 : (t > 1 ? 1 : t);
    return t * t * (3.0f - 2.0f * t);
}

// Post a one-line event banner to the DOM HUD (discoveries, first landings).
static void showEvent(const std::string& title, const std::string& sub) {
    EM_ASM({
        if (window.showEvent) window.showEvent(UTF8ToString($0), UTF8ToString($1));
    }, title.c_str(), sub.c_str());
}

static constexpr int KEY_R = 82;
static constexpr int KEY_M = 77;
static constexpr int KEY_F = 70;   // on foot: make air from carbon
static constexpr int KEY_T = 84;   // in open space: warp
static constexpr int KEY_C = 67;   // on foot: scanner pulse
static constexpr int KEY_1 = 49;   // on foot: 1, 2, 3 ... the item bar's slots
static constexpr int KEY_J = 74;   // the galaxy map (and from it, with a star drive, the jump)
static constexpr int KEY_N = 78;   // name the world you have just charted (docs/universe.md)
static constexpr int KEY_G = 71;   // on foot: throw a flare
static constexpr int KEY_P = 80;   // in flight: the autopilot, on and off
static constexpr float LANDING_MAX_SLOPE = 40.0f; // degrees off the local tangent
static constexpr int NUM_COWS = 5;

// What the equipment allows (Trade says what each level does): the ship's
// tank (the debug knob is the stock tank), the hold and its cow stalls, the
// suit's pack.
static float maxFuel() { return gDebug.maxFuel * Trade::fuelScale(app.upgrades[Trade::FuelTank]); }
static int maxCargo() { return Trade::cowStalls(app.upgrades[Trade::CargoBay]); }
static int packSize() { return Trade::packSize(app.upgrades[Trade::Pack]); }
static int holdSize() { return Trade::holdSize(app.upgrades[Trade::CargoBay]); }
// How much of the pack (or the hold) is taken: the materials in it. (Kit
// is on the item bar and takes no room.)
static int itemTotal(const int* a) {
    int n = 0;
    for (int i = 0; i < Items::MATERIALS; i++) n += a[i];
    return n;
}
static int packRoom() { return std::max(0, packSize() - itemTotal(app.pack)); }
static int holdRoom() { return std::max(0, holdSize() - itemTotal(app.hold)); }
// The upgrades that live in other objects' fields.
static void applyUpgrades() {
    app.astronaut.jetpackMax = Astronaut::JETPACK_MAX_FUEL * Trade::jetpackScale(app.upgrades[Trade::Jetpack]);
    // A new (or loaded) cutter starts cool.
    app.cutHeat = 0.0f;
    app.cutOverheat = false;
}
static void closeTrade();   // defined with the trading code
// Tell the other players about a change to the world (defined with the
// multiplayer code; does nothing when playing alone).
namespace Net {
void op(int kind, double a, double b = 0, double c = 0, double d = 0, double e = 0);
void ops(const double* v, int n);       // ...one with more to say: kind first, then the rest

// A player's state, as floats (see sendState for the layout).
constexpr int STATE = 37;
// The other players (filled from what the page hands over: netPeerCommit).
struct Peer {
    int id = -1;
    int planet = -1;
    float d[STATE] = {0};
    double seen = 0;          // when the last state came (seconds)
    Vec2 ship, astro;         // shown, planet-local (eased toward the state)
    bool placed = false;
    Lander lander;
    Astronaut walker;
    int swingSeen = 0;        // the last of their swings (d[29]) begun here
    bool blown = false;       // their ship has blown up (d[0] 3), as last seen here
};
std::vector<Peer> peers;

// FOES: the crawlers, bats and serpents of the others. Each creature
// belongs to the player whose game brought it out (its OWNER): that game
// moves it, has it hunt whoever of the players there is nearest, and sends
// it with its state (sendState, `e`). Here a copy is drawn where it was said
// to be; a cut of mine on it goes back to its owner (`h`, netHit) and is
// shown here at once; a bite of its lands on me when what I see of it
// reaches me. Sent per creature (FOE numbers): kind + 4 x its netId, state,
// seconds in it, x, y, vx, vy (planet-local), facing, one more (a crawler's
// size, a bat's roost, a serpent's turn), flash, hits left, seed.
constexpr int FOE = 12;
constexpr int MAX_FOES = 24;              // most sent at once
constexpr float BROOD_MARK = 8.0f;        // added to the size of a crawler that is an infested world's brood
enum FoeKind { CRAWLER = 0, BAT = 1, SERPENT = 2 };
struct Foe {
    int owner = -1, key = 0, kind = 0, planet = -1;
    Crawler c;                // the one of its kind is used
    Bat b;
    Serpent s;
    Vec2 at, vel;             // as last sent
    double seen = 0;          // when (seconds)
    bool placed = false;
    bool fresh = false;       // in its owner's latest list
    bool orphan = false;      // gone from its owner's list: shown leaving, then dropped
    float hold = 0.0f;        // seconds my own cut of it stands over what is sent
    bool bitMe = false;       // its attack under way has bitten me
    int swingHit = -1;        // the last swing of mine that hit it
    int state() const { return kind == CRAWLER ? (int)c.state : kind == BAT ? (int)b.state : (int)s.state; }
    Vec2 pos() const { return kind == CRAWLER ? c.local : kind == BAT ? b.local : s.local; }
};
std::vector<Foe> foes;
float foeIn[MAX_FOES * FOE];
struct Hit { int owner, key; Vec2 push; };
std::vector<Hit> hitsOut;                 // my cuts on theirs, to go with the next state
int foeSerial = 0;                        // numbers mine (netId)
float sendTimer = 0.0f;
double nowSec() { return emscripten_get_now() / 1000.0; }
// A player of the others, on foot at the world I am at, and where (planet-local).
bool hereOnFoot(const Peer& q) { return q.planet == app.dominantIdx && q.placed && q.d[7] > 0.5f; }
}
static void tearRoom(Planet& p, int idx, Vec2 at);       // defined with the rooms
static void climbLadder(float timeScale);
static bool hatchWanted();
static void pullFree(float dt);
static void keepOnFloors();
static void homeNumbers(std::vector<long long>& v);      // ...what the save keeps of them
static int readHome(const std::function<double(int)>& at, int i);
static void publishRooms();
static void saveGame();     // defined with the progress code
static void autoReset();    // the autopilot off, nothing remembered (defined with it)
static void rememberSystem();   // ...and the memory of systems you have been to, with the jump
static void recallSystem();
static void loadCharms();       // the chests you have opened and the charms from them (defined with the chests)
static void clearCharms();
// A short line at the bottom of the screen ("Pack full", "Needs Laser II").
static void notice(const std::string& text) {
    EM_ASM({ if (window.showNotice) window.showNotice(UTF8ToString($0)); }, text.c_str());
}

// What a body is called on screen: the name a player gave it, if any (with
// the generated one kept underneath, in kindLine), else the generated one.
static const std::string& displayName(const Planet& p) { return p.given.empty() ? p.name : p.given; }
// An infested world (world/infestation.h) with nests still on it: its kind says so.
static bool infestOn() { return gDebug.infest > 0.0f; }
static bool infestedNow(const Planet& p) { return infestOn() && p.infested && Infestation::alive(p) > 0; }
static std::string kindOf(const Planet& p) { return infestedNow(p) ? p.kind + ", infested" : p.kind; }
static std::string kindLine(const Planet& p) { return p.given.empty() ? kindOf(p) : p.name + "  \xc2\xb7  " + kindOf(p); }
// What is kept of an infested world, with what you have found of it (the
// save's "worlds", and the memory of systems: one number a world, its low
// two bits found and been to): whether its people have thanked you (4), and
// which of its nests you know to be gone, a bit each from 8 up.
static int infestBits(const Planet& p) {
    int nests = 0;
    for (int k = 0; k < (int)p.nests.size() && k < 16; k++) nests |= p.nests[k].hp <= 0 ? 1 << k : 0;
    return (p.thanked ? 4 : 0) | (nests << 3);
}
static void infestRecall(Planet& p, int bits) {
    if (!p.infested) return;
    p.thanked = p.thanked || (bits & 4);
    for (int k = 0; k < (int)p.nests.size() && k < 16; k++)
        if ((bits >> (3 + k)) & 1) p.nests[k].hp = 0;
    Infestation::settle(p, infestOn());
}
static bool cutNest(int idx, Vec2 push, bool mine = true);   // a cut of the blade on a nest (defined with the infested worlds)
static void tellNests();                        // ...and the nests I know to be gone, to a shared system's log
static std::string infestTalk();                // ...what a trader there has to say of it (pushTrade)
static void infestThanks(int post);             // ...and their thanks, once it is freed (openTrade)
static int gThanksPost = -1;                    // the post whose trader is thanking you, this visit

// Barycentric point-in-triangle test (ported from lander.js).
static bool pointInTriangle(Vec2 p, Vec2 a, Vec2 b, Vec2 c) {
    float area = 0.5f * (-b.y * c.x + a.y * (-b.x + c.x) + a.x * (b.y - c.y) + b.x * c.y);
    if (area == 0) return false;
    float s = (1.0f / (2.0f * area)) *
              (a.y * c.x - a.x * c.y + (c.y - a.y) * p.x + (a.x - c.x) * p.y);
    float t = (1.0f / (2.0f * area)) *
              (a.x * b.y - a.y * b.x + (a.y - b.y) * p.x + (b.x - a.x) * p.y);
    return s > 0 && t > 0 && s + t < 1;
}

// ============================================================================
static void spawnCows() {
    app.cows.clear();
    unsigned int s = 24601;
    auto rnd = [&s]() { s = s * 1664525u + 1013904223u; return (s >> 8) * (1.0f / 16777216.0f); };
    // Cluster the herd tightly around the ship's drop-in angle (-90). The planet
    // is huge (~32000 unit radius), so even half a degree is several hundred
    // units of arc — keep the spread small so you arrive right among them.
    for (int i = 0; i < NUM_COWS; i++) {
        // First cow sits right at the drop angle (you land next to it); the rest
        // spread slightly to either side.
        float angle = (i == 0) ? -90.0f : -90.0f + (rnd() * 1.0f - 0.5f);
        // Hooves (20*SCALE below center) rest on the blob shadow's contact
        // point, ~9 below the silhouette line (the ~40 degree ground view).
        float r = homePlanet().surfaceRadius(angle) + 7.0f;
        Cow cow;
        cow.spawn(homePlanet(), angle, r);
        app.cows.push_back(cow);
    }
}

static void updateActiveField();   // defined below (lazy destructible fields)
static Vec2 sunWorldPos();          // defined with the shader passes
static bool gShipBlown = false;     // my ship is the wreck of one that blew up (see blowUp)

// What there is to gather on foot within `reach` units of ground either side
// of an angle: the carbon in what grows there, how many rocks and crystals
// stand there, and how far off the nearest thing that grows is (1e9 = none).
struct Pickings { int carbon = 0, growing = 0, rocks = 0, crystals = 0; float nearest = 1e9f; };
static Pickings pickingsNear(const Planet& p, float angle, float reach) {
    Pickings k;
    const float perDeg = p.baseRadius * DEG2RAD;
    for (const Planet::Harvestable& h : p.harvest) {
        float off = std::fabs(std::fmod(h.angle - angle + 900.0f, 360.0f) - 180.0f) * perDeg;
        if (off > reach || !NearField::alive(h)) continue;
        if (h.kind == Planet::Harvestable::Rock) k.rocks++;
        else if (h.kind == Planet::Harvestable::Crystal) k.crystals++;
        else {
            k.carbon += NearField::yield(p, h).amount;
            k.growing++;
            k.nearest = std::fmin(k.nearest, off);
        }
    }
    return k;
}

// ---- Where the ship drops in ------------------------------------------------
// Everyone shares one universe, so new arrivals come down by one of the home
// world's trading posts, a short walk to one side of it (past the stall and
// the folk wandering about it). Which post, and where beside it, is chosen
// for what a new player needs in the first ten minutes: things growing in
// sight (the first job is to gather plants: carbon is fuel and air), and
// daylight ahead (the posts shut at night, and the night is dark and has
// crawlers in it). The user, 2026-12-04, of a first game that began by a post
// in the snow: "there was no plants in sight because we were on a snow
// mountain and we had to boringly walk somewhere." Until then it was the post
// with the highest sun, whatever grew there, and the levellest ground by it.
//
// It depends only on the world and the hour, so everyone who arrives about
// now comes down by the same post and new players meet. Rescues come back to
// the same post until you trade somewhere else. The home world only: the
// stock suit and tank are tuned for starting there. The herd stays at the
// ranch (-90 degrees), beside the home world's first post. The capture rig
// and the tests (?notitle) drop in at the ranch every time.
static constexpr float DROP_NEAR = 400.0f, DROP_FAR = 750.0f, DROP_STEP = 50.0f;   // how far to one side of the post
// A new game's ship comes down broken (see "The ship comes down broken"), no
// further off than this: near enough that a trader at the post reaches its
// hold (HOLD_REACH), and the locals mend it where it lies.
static constexpr float CRASH_FAR = 520.0f;
static constexpr float DROP_SIGHT = 350.0f;        // about what is on screen either way of a parked ship
static constexpr int   DROP_GREEN = 20;            // carbon growing in sight: plenty for the first job (FIRST_CARBON), twice over
static constexpr float DROP_DOWN = 1.0f;           // minutes: about what the first landing takes
static constexpr float DROP_DAY = 10.0f;           // ...and the stretch after it that should be daylight

// How good the hour is for beginning at a post: the minutes its stall is open
// (it is day there) in the first DROP_DAY after the ship is down, less three
// times any wait in the dark before it opens, and a little for a high sun
// now. `turn`: degrees a minute the sun moves round this world's sky (0 = it
// stands still, or nobody knows: any post in daylight is as good).
static float dropHour(float postAngle, float sunAngle, float turn) {
    float d = std::fmod(postAngle - sunAngle + 900.0f, 360.0f) - 180.0f;    // how far round from under the sun the post is
    const float open = acosd(Outposts::CLOSE_SUN);                          // ...and how far round a post shuts
    float bright = std::fmin(cosd(d), 0.5f);
    float rate = std::fabs(turn);
    if (rate < 0.5f) return (std::fabs(d) < open ? DROP_DAY : 0.0f) + bright;
    if (turn < 0.0f) d = -d;                                                // + is now the side the sun is coming to
    float shuts = std::fmod(d + open + 720.0f, 360.0f) / rate - DROP_DOWN;  // minutes after landing
    float opens = shuts - 2.0f * open / rate;
    if (shuts <= 0.0f) { shuts += 360.0f / rate; opens += 360.0f / rate; }  // shut by then: its next day
    float wait = std::fmax(opens, 0.0f);
    return std::fmax(std::fmin(shuts, DROP_DAY) - wait, 0.0f) - 3.0f * wait + bright;
}

// The places a ship might come down beside a post: every DROP_STEP from
// DROP_NEAR to `far` (DROP_FAR, or CRASH_FAR), to each side. For each one
// that is dry: its angle, the carbon growing in sight of it, and how uneven a
// ship's width of ground is there.
struct DropPlace { float angle; int carbon; float uneven; };
static std::vector<DropPlace> dropPlaces(const Planet& p, int post, float far = DROP_FAR) {
    std::vector<DropPlace> out;
    const float perDeg = p.baseRadius * DEG2RAD;
    for (float side = -1.0f; side <= 1.0f; side += 2.0f)
        for (float off = DROP_NEAR; off <= far + 0.5f; off += DROP_STEP) {
            float a = p.outposts[post].angle + side * off / perDeg;
            if (p.overWater(a)) continue;
            float lo = 1e30f, hi = -1e30f;
            for (float x = -60.0f; x <= 60.0f; x += 20.0f) {
                float r = p.surfaceRadius(a + x / perDeg);
                lo = std::fmin(lo, r); hi = std::fmax(hi, r);
            }
            out.push_back({a, pickingsNear(p, a, DROP_SIGHT).carbon, hi - lo});
        }
    return out;
}

// Which of a world's posts to begin by, with the sun at `sunAngle` and
// turning `turn` degrees a minute: the best hour (dropHour), marked down
// where little or nothing grows in sight of the ground beside it (a post in
// the snow, or on bare rock, is a quarter as good as one in the green). -1 =
// the world has none. `scoreOut`: how good the pick is.
static int dropPost(const Planet& p, float sunAngle, float turn, float* scoreOut = nullptr, float far = DROP_FAR) {
    int best = -1;
    float bestScore = -1e30f;
    for (int i = 0; i < (int)p.outposts.size(); i++) {
        int carbon = 0;
        for (const DropPlace& d : dropPlaces(p, i, far)) carbon = std::max(carbon, d.carbon);
        float score = dropHour(p.outposts[i].angle, sunAngle, turn);
        if (score > 0.0f) score *= std::clamp((float)carbon / DROP_GREEN, 0.25f, 1.0f);
        if (score > bestScore) { bestScore = score; best = i; }
    }
    if (scoreOut) *scoreOut = bestScore;
    return best;
}

// Degrees a minute the sun moves round a world's sky: worlds do not spin, so
// it is the world going round its star. 0 for a moon (its sky turns with its
// planet's year; nobody begins on one), and while the debug panel holds the
// sun still.
static float sunTurn(const Planet& p) {
    return p.orbitParent == app.sunIdx && !p.orbitPinned ? p.orbitSpeed * 3600.0f : 0.0f;
}

static float dropSpot(int& post, float far = DROP_FAR) {
    post = -1;
    const Planet& p = homePlanet();
    bool fixed = EM_ASM_INT({ return new URLSearchParams(window.location.search).has('notitle') ? 1 : 0; }) != 0;
    if (fixed || p.outposts.empty()) return -90.0f;
    const float perDeg = p.baseRadius * DEG2RAD;
    Vec2 toSun = (sunWorldPos() - p.center).normalize();
    post = dropPost(p, atan2d(toSun.y, toSun.x), sunTurn(p), nullptr, far);
    // Beside it: where the most grows in sight, and of the places about as
    // green as that, one of the levellest (any of those, so that people who
    // arrive together are not all set down on one spot).
    std::vector<DropPlace> places = dropPlaces(p, post, far);
    if (places.empty()) return p.outposts[post].angle + 420.0f / perDeg;
    int most = 0;
    for (const DropPlace& d : places) most = std::max(most, d.carbon);
    int enough = std::min(most, DROP_GREEN);
    float level = 1e30f;
    for (const DropPlace& d : places) if (d.carbon >= enough) level = std::fmin(level, d.uneven);
    std::vector<float> good;
    for (const DropPlace& d : places) if (d.carbon >= enough && d.uneven <= level + 8.0f) good.push_back(d.angle);
    float a = good[std::min((int)(emscripten_random() * good.size()), (int)good.size() - 1)];
    return a + (emscripten_random() - 0.5f) * 40.0f / perDeg;
}

// My colour (livery.h): the ship's lights and the suit's trim match.
static void setMyHue(int hue) {
    app.myHue = hue;
    app.lander.livery.set((float)hue);
    app.astronaut.livery = app.lander.livery;
}

// The ship drops in over the home world, as at the very start: a new game,
// or arriving in a new system after a jump. Moves things; owns nothing.
// `crash`: it comes down broken instead (a new game: beginCrash).
static float gCrashT = -1.0f;                   // seconds into the new game's fall (-1 = not falling: beginCrash)
static void beginCrash(float angle);
static void startRun(bool crash = false) {
    // (No fall left over: the page readies a new game behind the title, and
    // that one comes down broken. Arriving through a jump starts a run over
    // it, and the crash used to play out when the ship touched down.)
    gCrashT = -1.0f;
    app.lander.reset();
    gShipBlown = false;
    app.lander.fuel = std::min(gDebug.startFuel, maxFuel());     // enough to get down, no more
    int post;
    float drop = dropSpot(post, crash ? CRASH_FAR : DROP_FAR);
    app.lander.spawnOnPlanet(homePlanet(), drop);
    if (post >= 0) { app.lastPostPlanet = app.homeIdx; app.lastPostIdx = post; }
    // Bring the home field back before anything (the cows) reads the home
    // surface, so they stand on the gridded ground rather than the analytic
    // silhouette.
    app.dominantIdx = app.stuckIdx = app.homeIdx;
    updateActiveField();
    app.state = PLAYING;
    app.mapMode = false;
    app.warp = 1;
    autoReset();
    app.camAlt = 2000.0f;
    app.camBody = -1;               // (the worlds may be another system's now)
    app.particles.clear();
    app.crawlers.clear();
    app.bats.clear();
    app.crawlerPlanet = -1;
    app.laserOn = false;
    app.laserTarget = app.hoverTarget = -1;
    app.laserProp = app.hoverProp = -1;
    app.laserOre = app.hoverOre = -1;
    app.burnOre = -1;
    app.cutHeat = 0.0f;
    app.cutOverheat = false;
    closeTrade();
    spawnCows();
    app.spacewalking      = false;
    app.astronaut.active  = false;
    app.suit = 1.0f;
    app.hits = maxHits();

    app.view.focusX = app.lander.pos.x;
    app.view.focusY = app.lander.pos.y;
    // Start already framed for the drop-in altitude (2000 above the ground),
    // not at the ground zoom: otherwise the first second is a lurch outward.
    app.view.scale = std::fmin(gDebug.cameraGroundZoom, app.height * gDebug.cameraFraming / 2000.0f);

    // Align the initial roll so gravity points screen-down.
    Vec2 g = app.lander.gravityAt(homePlanet(), app.lander.pos);
    app.view.rotation = 90.0f - atan2d(g.y, g.x);
    if (crash) beginCrash(drop);
}

// Does a new game begin with the ship coming down broken? Always, but for
// the capture rig and the tests (?notitle), which drop in flying at the ranch
// as before unless they ask for it (?notitle&wreck).
static bool wreckStart() {
    return EM_ASM_INT({
        var q = new URLSearchParams(window.location.search);
        return !q.has('notitle') || q.has('wreck') ? 1 : 0;
    }) != 0;
}

// A new game: nothing owned, nothing charted, the stalls restocked.
static void newGame() {
    for (int i = 0; i < App::ITEM_COUNT; i++) app.pack[i] = app.hold[i] = 0;
    app.cargo = 0;
    app.inventoryDirty = true;
    app.credits = 0;
    app.creditsDirty = true;
    for (int i = 0; i < Trade::UPGRADES; i++) app.upgrades[i] = 0;
    app.flags = 0;
    app.everHeld = 0;
    app.xp = 0;
    app.dirt = 0;
    app.dirtEver = false;
    app.building = false;
    app.lastPostPlanet = app.lastPostIdx = -1;
    app.jumps = 0;
    app.thrown.clear();
    app.stores.assign(app.planets.size(), {});
    app.placing = false;
    app.toolMode = 0;
    app.broken = wreckStart() ? 2 : 0;
    for (int i = 0; i < (int)app.planets.size(); i++) {
        Planet& p = app.planets[i];
        p.discovered = p.isSun || i == app.homeIdx;
        p.visited = i == app.homeIdx;
        for (Planet::Outpost& o : p.outposts) {
            o.stock[0] = o.stock[1] = -1;
            o.met = false;
        }
    }
    applyUpgrades();
    startRun(app.broken > 0);
}

// Local terrain slope test (ports checkSafeLanding's flatness check): compare
// the surface segment around `angle` against the pure circular tangent.
static bool terrainFlat(const Planet& p, float angle) {
    float a1 = angle - 0.5f, a2 = angle + 0.5f;
    float r1 = p.surfaceRadius(a1), r2 = p.surfaceRadius(a2);
    Vec2 p1(p.center.x + r1 * cosd(a1), p.center.y + r1 * sind(a1));
    Vec2 p2(p.center.x + r2 * cosd(a2), p.center.y + r2 * sind(a2));
    Vec2 s = (p2 - p1).normalize();
    float tx = -sind(angle), ty = cosd(angle);   // tangent (perp to radial)
    float alignment = fabsf(s.x * tx + s.y * ty);
    return acosd(alignment) < LANDING_MAX_SLOPE;
}

static void splashDown(const Planet& p, Vec2 at, Vec2 vel, float size);   // defined with the particles

static void onLanded();    // progress: first landings, the save (defined below)
static void onCrashed();   // progress: what a crash costs (defined below)
static void blowUp(const Planet& p, float speed);   // the ship came down too fast (defined with dying)
static void loadLost();           // what you lost where you died, kept between visits (defined with dying)
static void clearLost();
static void saveExplored();       // what you have seen of each world (defined with the world map)
static void loadExplored();
static void clearExplored();

// Track altitude every frame; while PLAYING, judge ground contact as a safe
// landing (slow, upright, flat) or a crash.
static void updateContact() {
    Lander& l = app.lander;
    Planet& p = dominantPlanet();
    float dx = l.pos.x - p.center.x;
    float dy = l.pos.y - p.center.y;
    float d = sqrtf(dx * dx + dy * dy);
    float angle = atan2d(dy, dx);
    // What is under the ship: the ground, or water standing over it — it
    // comes down on either, and floats on the second.
    bool water = p.overWater(angle);
    float alt = d - p.visibleRadius(angle);
    l.altitude = alt > 0 ? alt : 0;

    if (!l.active) return;
    l.updateClearing(p, alt);
    if (alt <= l.radius && !l.clearingGround()) {
        // Speed is judged relative to the body — landing on an orbiting moon
        // means matching its velocity, not the world frame's.
        bool speedSafe = (l.vel - p.orbitVel).length() < std::min(gDebug.blowSpeed, Lander::LANDING_MAX_SPEED);
        bool upright = l.isUpright(p);
        bool flat = water || terrainFlat(p, angle);   // water is always level
        app.stuckIdx = app.dominantIdx;
        if (water) splashDown(p, l.pos, l.vel - p.orbitVel, l.radius);
        if (speedSafe && upright && flat) {
            l.land(p);
            app.state = LANDED;
            onLanded();
        } else {
            // Too fast, and it blows up; slow enough but tipped over, or on
            // ground too steep, and it is wrecked whole, as before.
            if (!speedSafe) blowUp(p, (l.vel - p.orbitVel).length());
            l.crash();
            l.landingOffset = l.pos - p.center;   // the wreck stays on the body
            app.state = CRASHED;
            onCrashed();
        }
    }
}

// Fullscreen quad covering clip space, shared by all the shader passes.
static void initShaderPasses() {
    app.atmoProgram = Shader::createProgram(kFsVert, kAtmoFrag);
    app.cloudProgram = Shader::createProgram(kFsVert, kCloudFrag);
    app.bodyProgram = Shader::createProgram(kFsVert, kBodyFrag);
    app.waterProgram = Shader::createProgram(kFsVert, kWaterFrag);
    app.plumeProgram = Shader::createProgram(kFsVert, kPlumeFrag);
    app.caveDarkProgram = Shader::createProgram(kFsVert, kCaveDarkFrag);

    float quad[] = { -1, -1,  1, -1,  -1, 1,  -1, 1,  1, -1,  1, 1 };
    glGenVertexArrays(1, &app.fsVao);
    glGenBuffers(1, &app.fsVbo);
    glBindVertexArray(app.fsVao);
    glBindBuffer(GL_ARRAY_BUFFER, app.fsVbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), (void*)0);
    glEnableVertexAttribArray(0);

    // Float texture holding the terrain radius per angle (one silhouette row
    // per planet), so the sky/cloud/body shaders know where each ground meets
    // its sky. As wide as the planets' own outline tables (Planet::LUT_N), so
    // the GPU and the CPU read the very same outline — or as wide as this GPU
    // allows, if that is less.
    GLint maxTex = 2048;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTex);
    app.terrainN = Planet::LUT_N;
    while (app.terrainN > maxTex && app.terrainN > 2048) app.terrainN /= 2;
    glGenTextures(1, &app.terrainTex);
    glBindTexture(GL_TEXTURE_2D, app.terrainTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R32F, app.terrainN, SHADER_MAX_PLANETS, 0, GL_RED, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    // Density-field texture for the body pass; (re)allocated to the grid size
    // in uploadFieldTexture once the planet exists.
    glGenTextures(1, &app.fieldTex);

    // Carve-map texture (what has been dug, in a window round the player):
    // fixed size, filled by uploadCarveTexture / uploadCarveRegion.
    glGenTextures(1, &app.carveTex);
    glBindTexture(GL_TEXTURE_2D, app.carveTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R16F, CarveMap::N, CarveMap::N, 0, GL_RED, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    // ...the dirt built in that window (CarveMap: Fill), the same size...
    glGenTextures(1, &app.fillTex);
    glBindTexture(GL_TEXTURE_2D, app.fillTex);
    {
        std::vector<float> none((size_t)CarveMap::N * CarveMap::N, -CarveMap::OPEN);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R16F, CarveMap::N, CarveMap::N, 0, GL_RED, GL_FLOAT, none.data());
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    // ...and which of its dug samples the water has got into (CarveMap::wet).
    glGenTextures(1, &app.wetTex);
    glBindTexture(GL_TEXTURE_2D, app.wetTex);
    {
        std::vector<unsigned char> dry((size_t)CarveMap::N * CarveMap::N, 0);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, CarveMap::N, CarveMap::N, 0, GL_RED, GL_UNSIGNED_BYTE, dry.data());
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    // The exhaust's fluid grid: fire and smoke per cell (half floats, which
    // filter smoothly everywhere; its border cells are always empty).
    glGenTextures(1, &app.plumeTex);
    glBindTexture(GL_TEXTURE_2D, app.plumeTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RG16F, Plume::S, Plume::S, 0, GL_RG, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

// Mirror the active planet's TerrainField corner grid into the R16F field
// texture. R16F is linearly filterable in core ES 3.0 (R32F is not), and
// half-float precision is ample where it matters: near the 0 iso-line.
static void uploadFieldTexture() {
    if (app.activeFieldIdx < 0) return;
    const TerrainField& f = app.planets[app.activeFieldIdx].field;
    glBindTexture(GL_TEXTURE_2D, app.fieldTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R16F, f.cornersX(), f.cornersY(), 0,
                 GL_RED, GL_FLOAT, f.corners().data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

// Mirror the active planet's carve window into its texture: all of it (after
// the window was rebuilt around the player)...
static void uploadCarveTexture() {
    if (app.activeFieldIdx < 0) return;
    CarveMap& c = app.planets[app.activeFieldIdx].carve;
    if (!c.ready()) return;
    glBindTexture(GL_TEXTURE_2D, app.carveTex);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, CarveMap::N, CarveMap::N, GL_RED, GL_FLOAT, c.data().data());
    // The built dirt goes with it...
    glBindTexture(GL_TEXTURE_2D, app.fillTex);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, CarveMap::N, CarveMap::N, GL_RED, GL_FLOAT, c.fillData().data());
    // ...and the flooded samples.
    c.takeWetDirty();
    glBindTexture(GL_TEXTURE_2D, app.wetTex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, CarveMap::N, CarveMap::N, GL_RED, GL_UNSIGNED_BYTE, c.wet().data());
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
}

// The part of the flooded-samples mirror that changed since it was last sent
// (a bite let the water into more dug space).
static void uploadWetChanges() {
    if (app.activeFieldIdx < 0) return;
    CarveMap& c = app.planets[app.activeFieldIdx].carve;
    if (!c.ready()) return;
    CarveMap::Rect rc = c.takeWetDirty();
    if (rc.empty()) return;
    app.floodedNow += (rc.i1 - rc.i0 + 1) * (rc.j1 - rc.j0 + 1);
    glBindTexture(GL_TEXTURE_2D, app.wetTex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, CarveMap::N);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, rc.i0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, rc.j0);
    glTexSubImage2D(GL_TEXTURE_2D, 0, rc.i0, rc.j0, rc.i1 - rc.i0 + 1, rc.j1 - rc.j0 + 1,
                    GL_RED, GL_UNSIGNED_BYTE, c.wet().data());
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
}

// ...or just the samples one bite touched (UNPACK_ROW_LENGTH copies the
// sub-rect straight out of the full CPU grid). This is the whole GPU cost of
// a dig.
static void uploadCarveRegion(CarveMap::Rect rc) {
    if (rc.empty() || app.activeFieldIdx < 0) return;
    const CarveMap& c = app.planets[app.activeFieldIdx].carve;
    if (!c.ready()) return;
    glBindTexture(GL_TEXTURE_2D, app.carveTex);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, CarveMap::N);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, rc.i0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, rc.j0);
    glTexSubImage2D(GL_TEXTURE_2D, 0, rc.i0, rc.j0, rc.i1 - rc.i0 + 1, rc.j1 - rc.j0 + 1,
                    GL_RED, GL_FLOAT, c.data().data());
    // (A bite cuts built dirt too, and a ball of dirt is only built dirt.)
    if (c.anyFill()) {
        glBindTexture(GL_TEXTURE_2D, app.fillTex);
        glTexSubImage2D(GL_TEXTURE_2D, 0, rc.i0, rc.j0, rc.i1 - rc.i0 + 1, rc.j1 - rc.j0 + 1,
                        GL_RED, GL_FLOAT, c.fillData().data());
    }
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    uploadWetChanges();
}

// Upload one planet's outline table to that planet's row of the terrain
// texture. Call after its terrain changes.
static void uploadTerrainLUT(int planetIdx) {
    const int N = app.terrainN;
    static std::vector<float> lut;
    lut.resize(N);
    const Planet& p = app.planets[planetIdx];
    for (int k = 0; k < N; k++) {
        lut[k] = p.surfaceRadius(k * (360.0f / N));
    }
    glBindTexture(GL_TEXTURE_2D, app.terrainTex);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, planetIdx, N, 1, GL_RED, GL_FLOAT, lut.data());
}

// ---- Day/night light, CPU side (mirror of LIGHT_GLSL) ---------------------
// The per-planet numbers the light model needs, derived from the planet's air.
struct LightParams {
    float extK[3];    // extinction x sunset strength
    float twi[3];     // twilight ambient color
    float night[3];   // night ambient color
    float width;      // twilight half-width in sunDot units
};

static LightParams lightParams(const Planet& p) {
    LightParams L{};
    if (p.isSun || !p.atmosphere) {
        // No air: white light, no afterglow, a narrow hard terminator.
        float n = (0.14f + gDebug.nightDarkness) * 0.40f;
        L.night[0] = L.night[1] = L.night[2] = n;
        L.width = 0.06f;
        return L;
    }
    const float ozone[3] = {0.00065f, 0.00188f, 0.00008f};
    float mx = std::fmax(p.look.skyBeta[0], std::fmax(p.look.skyBeta[1], p.look.skyBeta[2]));
    float level = 0.14f + gDebug.nightDarkness;       // 0.30 at the default knob
    for (int k = 0; k < 3; k++) {
        float ext = p.look.skyBeta[k] + p.look.mieBeta[k] + ozone[k];
        L.extK[k] = ext * gDebug.atmExtinction;
        float tint = mx > 0 ? p.look.skyBeta[k] / mx : 1.0f;
        // Twilight = what is left of the sunlight at the horizon (deep red on
        // a blue-sky world) plus the sky's own scattered color: rose.
        float sunLow = expf(-L.extK[k] * 11.7f);
        L.twi[k] = (sunLow * 1.25f + tint * 0.42f) * 0.85f;
        L.night[k] = level * (0.65f + 0.60f * tint);
    }
    L.width = gDebug.nightSoftness;
    return L;
}

static float lightDirect(const LightParams& L, float s) {
    return smoothstepf(-0.33f * L.width, L.width, s);
}

// Color of the light on the ground where the sun stands at sine-elevation s.
static void groundLight(const LightParams& L, float s, float out[3]) {
    float w = L.width;
    float airmass = 1.0f / std::fmax(s * 0.9f + 0.1f, 0.05f);
    float excess = std::fmax(airmass - 2.0f, 0.0f);
    float direct = lightDirect(L, s);
    float twi = smoothstepf(-1.6f * w, -0.2f * w, s) * (1.0f - smoothstepf(-0.17f * w, 0.8f * w, s));
    float night = 1.0f - smoothstepf(-1.6f * w, 0.0f, s);
    for (int k = 0; k < 3; k++)
        out[k] = expf(-L.extK[k] * excess) * direct + L.twi[k] * twi + L.night[k] * night;
}

// Light where a planet-relative direction points (angle in degrees).
static void groundLightAt(const Planet& p, const LightParams& L, Vec2 toSun, float angleDeg, float out[3]) {
    (void)p;
    groundLight(L, cosd(angleDeg) * toSun.x + sind(angleDeg) * toSun.y, out);
}

// Upload the light-model arrays (LIGHT_GLSL) to the bound program.
static void setLightUniforms(GLuint pr) {
    const int N = SHADER_MAX_PLANETS;
    float extK[N * 3] = {0}, twi[N * 3] = {0}, night[N * 3] = {0}, width[N];
    for (int i = 0; i < N; i++) width[i] = 0.3f;
    int count = (int)app.planets.size();
    if (count > N) count = N;
    for (int i = 0; i < count; i++) {
        LightParams L = lightParams(app.planets[i]);
        for (int k = 0; k < 3; k++) {
            extK[i * 3 + k] = L.extK[k];
            twi[i * 3 + k] = L.twi[k];
            night[i * 3 + k] = L.night[k];
        }
        width[i] = L.width;
    }
    glUniform3fv(glGetUniformLocation(pr, "u_extK"), N, extK);
    glUniform3fv(glGetUniformLocation(pr, "u_twiCol"), N, twi);
    glUniform3fv(glGetUniformLocation(pr, "u_nightAmb"), N, night);
    glUniform1fv(glGetUniformLocation(pr, "u_twiWidth"), N, width);
}

// Shared uniform setup: camera reconstruction params common to both passes.
static void setPassViewUniforms(GLuint pr) {
    glUniform2f(glGetUniformLocation(pr, "u_resolution"), (float)app.width, (float)app.height);
    glUniform2f(glGetUniformLocation(pr, "u_viewFocus"), app.view.focusX, app.view.focusY);
    glUniform2f(glGetUniformLocation(pr, "u_screenCenter"), app.width * 0.5f, app.height * 0.5f);
    glUniform1f(glGetUniformLocation(pr, "u_viewScale"), app.view.scale);
    glUniform1f(glGetUniformLocation(pr, "u_viewRotation"), app.view.rotation * DEG2RAD);
}

// Planet body pass: SDF fill + material + slope lighting + terminator, all per
// pixel from the field texture (see kBodyFrag). Drawn premultiplied-over so the
// rock occludes the stars and the sky shows through everywhere else.
// Main: the bodies. Veil: the front ground laid back over holes. CaveMask:
// no color, only the cave's open space marked in the stencil (drawCaveMask).
enum class BodyPass { Main, Veil, CaveMask, Built };
static bool drawBodyPass(BodyPass pass = BodyPass::Main);   // defined after sunWorldPos (uses it)

// World position of the sun — the actual star body. It kinematically orbits the
// home planet (see init) at the old day-cycle rate, so the drifting terminator,
// sunsets, and cloud shading behave exactly as they did with the fake sun lamp.
// This single point is the light source for every pass AND where the visible
// sun is drawn, so they all agree.
static Vec2 sunWorldPos() {
    return app.planets[app.sunIdx].center;
}

// How far the player has climbed out of the dominant body's sky: 0 from the
// ground up through the lower air, ramping to 1 across the upper atmosphere so
// the changeover completes right at the top. Airless bodies use the height an
// atmosphere WOULD have, so their surface dressing fades on the same schedule.
static float climbRamp() {
    const Planet& p = dominantPlanet();
    Vec2 pp = playerPos();
    float distC = dist(pp.x, pp.y, p.center.x, p.center.y);
    float thickness = p.atmosphere ? p.atmosphereThickness()
                                   : p.baseRadius * gDebug.atmosphereScale;
    float altFrac = (distC - p.baseRadius) / (thickness > 1.0f ? thickness : 1.0f);
    return altFrac <= 0.55f ? 0.0f
         : altFrac >= 1.0f  ? 1.0f
         : (altFrac - 0.55f) / (1.0f - 0.55f);
}

// How strongly the sky + clouds fill the planet disk: 0 near the surface (so
// the ground stays clear in front of you) ramping to gDebug.spaceHaze once
// you're clearly out in space. This makes the atmosphere read as a full sphere
// with the planet showing through.
static float spaceOverlay() {
    return climbRamp() * gDebug.spaceHaze;
}

// Strength of everything that only makes sense seen from the ground — ridge
// layers, cast shadows, light shafts, sky-dome bodies, motes. Fades out on the
// climb to space AND when the camera is pulled far back (wheel zoom / map), so
// none of it is ever left hanging around a planet that has become a small disc.
static float surfaceDressing() {
    float zoomK = app.view.scale / (gDebug.cameraGroundZoom > 1e-4f ? gDebug.cameraGroundZoom : 1e-4f);
    return (1.0f - climbRamp()) * smoothstepf(0.10f, 0.30f, zoomK);
}

// ============================================================================
// The beam (on foot): collecting and digging. Hold the mouse button to fire
// at the cursor. Plants and minerals on the ground strip (Planet::harvest,
// placed in depth by nearfield.cpp) come apart under it and fly to the
// player; bare ground it digs into (updateLaser has which is which).
// ============================================================================
static constexpr float LASER_RANGE = 300.0f;        // collecting: world units from the player
// Digging.
static constexpr float CUT_REACH = 120.0f;          // how far the digging reaches
static constexpr float CUT_RADIUS = 20.0f;          // a bite is a circle this big (a tunnel 40 high: the figure needs 36.5)
static constexpr float CUT_BITE = 3.0f;             // how deep each bite goes into the face
static constexpr float CUT_INTERVAL = 0.06f;        // seconds between bites while held (~50 units/s)
static constexpr float BURN_WAIT = 1.2f;            // held this long on ore it cannot take, the beam starts to burn it
static constexpr float CUT_COOL_DELAY = 0.3f;       // the cutter starts cooling this long after it last cut
                                                    // (and takes Trade::cutterCool to cool from overheated)

static float fxRand() {
    app.fxSeed ^= app.fxSeed << 13;
    app.fxSeed ^= app.fxSeed >> 17;
    app.fxSeed ^= app.fxSeed << 5;
    return (app.fxSeed & 0xffffffu) * (1.0f / 16777216.0f);
}

// World point under a canvas pixel (the inverse of View::matrix; the same
// reconstruction the fullscreen shaders do per fragment).
static Vec2 screenToWorld(float mx, float my) {
    float cx = mx - app.width * 0.5f, cy = my - app.height * 0.5f;
    float c = cosd(-app.view.rotation), s = sind(-app.view.rotation);
    return Vec2((c * cx - s * cy) / app.view.scale + app.view.focusX,
                (s * cx + c * cy) / app.view.scale + app.view.focusY);
}

// ...and back: the canvas pixel a world point is drawn at.
static Vec2 worldToScreen(Vec2 w) {
    float dx = (w.x - app.view.focusX) * app.view.scale, dy = (w.y - app.view.focusY) * app.view.scale;
    float c = cosd(-app.view.rotation), s = sind(-app.view.rotation);
    return Vec2(c * dx + s * dy + app.width * 0.5f, -s * dx + c * dy + app.height * 0.5f);
}

// ============================================================================
// Wind. A world with air has one: it blows one way round the world (which
// way, and how hard, go with the world) and comes in gusts some hundreds of
// units long that travel downwind. Grass and plants lean with it
// (NearField::Frame::wind), rain slants with it and snow is carried by it
// (drawWeather), and it is drawn: see drawWind. It moves nothing else, yet:
// not the ship, not smoke. (The user's note, 2026-11-30: "add
// wind and swirls of wind.")
// ============================================================================
struct Wind { float strength; float dir; };     // how windy the world is, 0..1; +1 = the way angles grow, -1 = the other
static Wind worldWind(const Planet& p) {
    if (p.isSun || !p.atmosphere) return Wind{0.0f, 1.0f};
    //                             temperate desert ice   volcanic jungle exotic barren
    static const float byKind[7] = {0.55f,   1.0f,  0.9f, 0.7f,    0.35f, 0.6f,  0.0f};
    unsigned int h = p.seed * 2654435761u;
    float k = byKind[p.archetype < 0 || p.archetype > 6 ? 0 : p.archetype];
    if (p.archetype == 5) k = 0.2f + 0.8f * (float)((h >> 8) & 0xffffu) / 65535.0f;     // an exotic world: anything
    return Wind{k, ((h >> 3) & 1u) ? 1.0f : -1.0f};
}
// How hard it is blowing at a place on a world right now, 0..1. (Off the
// shared clock: online, everyone feels the same gust.)
static float gustAt(const Planet& p, float angleDeg) {
    Wind w = worldWind(p);
    if (w.strength <= 0.0f) return 0.0f;
    float t = (float)std::fmod(app.worldFrames / 60.0, 3600.0);
    // Gusts about 700 units from one to the next, a whole number of them
    // round the world (so there is no seam), moving downwind at ~80 units a second.
    float n = std::max(1.0f, roundf(p.baseRadius / 700.0f)), a = angleDeg * DEG2RAD;
    float drift = w.dir * t * 80.0f / std::max(1.0f, p.baseRadius);
    float g = 0.5f + 0.32f * sinf(n * (a - drift)) + 0.18f * sinf(roundf(n * 2.3f) * (a - drift * 0.6f) + 1.7f);
    g = g < 0.0f ? 0.0f : (g > 1.0f ? 1.0f : g);
    return w.strength * (0.2f + 0.8f * g * g);
}

// ============================================================================
// Rain and snow. A world with air and weather has fronts of it: long bands
// that travel downwind round the world, so at any one place it comes and
// goes, a couple of minutes of it and then a longer break. How much of a
// world is under one at a time goes with the kind of world: a jungle most,
// then ice and temperate, a desert hardly ever, a volcanic world and a moon
// never. It falls as snow on an ice world, and anywhere the ground it lands
// on is snow (the caps of the mountains, on a world whose caps are snow); as
// rain everywhere else. Off the shared clock, like the wind: online,
// everyone is under the same sky. It is drawn (drawWeather, and the sky
// closes in: drawWeatherVeil, drawCloudsPass) and does nothing else, yet:
// nothing gets wet, cold or slippery. (The user, 2026-12-02: "Let's add rain
// and snow".)
// ============================================================================
// The share of a world that is under rain or snow at any moment (0: never).
static float worldWet(const Planet& p) {
    if (p.isSun || !p.atmosphere) return 0.0f;
    //                             temperate desert ice    volcanic jungle exotic barren
    static const float byKind[7] = {0.24f,   0.04f, 0.34f, 0.0f,    0.48f, 0.0f,  0.0f};
    int a = p.archetype < 0 || p.archetype > 6 ? 0 : p.archetype;
    float k = byKind[a];
    if (a == 5) {                                           // an exotic world: anything, a third of them none
        float h = (float)(((p.seed * 2246822519u) >> 9) & 0xffffu) / 65535.0f;
        k = h < 0.33f ? 0.0f : 0.08f + 0.42f * (h - 0.33f) / 0.67f;
    }
    k *= gDebug.weather;
    return k < 0.0f ? 0.0f : (k > 0.9f ? 0.9f : k);
}
// Whether anything can fall here at all (the debug panel can pin it on, on
// any world with air).
static bool hasWeather(const Planet& p) {
    if (p.isSun || !p.atmosphere) return false;
    return gDebug.weatherNow >= 0.0f ? gDebug.weatherNow > 0.0f : worldWet(p) > 0.0f;
}
// The fronts are three waves added up (frontWave, -0.62 .. 0.62); it rains
// where the sum is over a level. This is the level that leaves a given share
// of a world under it: worked out once, by trying every pairing of the three.
static float frontLevel(float share) {
    static std::vector<float> sorted;
    if (sorted.empty()) {
        const int n = 30;
        sorted.reserve(n * n * n);
        for (int i = 0; i < n; i++) for (int j = 0; j < n; j++) for (int k = 0; k < n; k++)
            sorted.push_back(0.30f * sinf(6.2831853f * (i + 0.5f) / n) + 0.20f * sinf(6.2831853f * (j + 0.5f) / n) +
                             0.12f * sinf(6.2831853f * (k + 0.5f) / n));
        std::sort(sorted.begin(), sorted.end());
    }
    float at = (1.0f - share) * (float)(sorted.size() - 1);
    int i = (int)at;
    if (i < 0) return sorted.front();
    if (i >= (int)sorted.size() - 1) return sorted.back();
    return sorted[i] + (sorted[i + 1] - sorted[i]) * (at - (float)i);
}
// How hard it is coming down at a place on a world right now, 0..1.
static float fallAt(const Planet& p, float angleDeg) {
    if (p.isSun || !p.atmosphere) return 0.0f;
    if (gDebug.weatherNow >= 0.0f) return gDebug.weatherNow > 1.0f ? 1.0f : gDebug.weatherNow;
    float wet = worldWet(p);
    if (wet <= 0.0f) return 0.0f;
    // Fronts some 22,000 units from one to the next (a whole number of them
    // round the world, so there is no seam), travelling downwind at ~55
    // units a second: one is overhead for a couple of minutes. A shorter
    // wave going slower and a long one going the other way keep any two
    // from being alike.
    double R = std::max(1.0f, p.baseRadius), t = app.worldFrames / 60.0;
    double n1 = std::max(2.0, std::round(R / 3500.0)), n2 = std::round(n1 * 1.7) + 1.0, n3 = std::max(1.0, std::round(n1 * 0.45));
    double a = (double)angleDeg * DEG2RAD, drift = (double)worldWind(p).dir * t * 55.0 / R;
    double own = (double)((p.seed * 2654435761u) >> 12 & 0xfffu) * (6.283185307179586 / 4096.0);   // each world its own
    auto wave = [](double x) { return sinf((float)std::fmod(x, 6.283185307179586)); };
    float f = 0.30f * wave(n1 * (a - drift) + own) + 0.20f * wave(n2 * (a - drift * 0.55) + own * 2.0 + 2.1) +
              0.12f * wave(n3 * (a + drift * 0.3) + own * 3.0 + 4.0);
    float level = frontLevel(wet);
    return smoothstepf(level, level + 0.20f, f);
}
// What comes down at a place: snow where it lands on snow, rain elsewhere.
// (`ground`: the surface radius there, if the caller has it; < 0 to look it up.)
static bool snowsAt(const Planet& p, float angleDeg, float ground = -1.0f) {
    if (gDebug.weatherKind >= 0.0f) return gDebug.weatherKind > 0.5f;
    if (p.archetype == 2) return true;                      // an ice world: all of it
    if (!p.look.snowCaps) return false;
    if (ground < 0.0f) ground = p.surfaceRadius(angleDeg);
    return p.groundBand(p.center + Vec2(cosd(angleDeg), sind(angleDeg)) * ground) == 4;
}

// The plants' clock. Grass and plants move in the air all the time and
// faster in a gust: this clock is what they move by, and it is the gust that
// runs it on faster. (It was the frame clock times the wind's strength once,
// which makes every change in the wind a jump in where a plant is, and a
// bigger one the longer the game has run: ten minutes in, the trees shook.
// The user, 2026-12-02: "some of the trees shake a little too fast in the
// wind.") A turn every 3.5 s in still air, down to one every 1.6 s in the
// hardest gust on the windiest world; a tree goes at about half that
// (Flora::draw).
static void updateSway(float dt) {
    const Planet& p = dominantPlanet();
    float viewAngle = atan2d(app.view.focusY - p.center.y, app.view.focusX - p.center.x);
    app.swayRate = 1.8f + 2.1f * gustAt(p, viewAngle);
    app.swayClock = std::fmod(app.swayClock + (double)app.swayRate * (double)dt, (double)Flora::SWAY_WRAP);
}

// The slice of the near field that is on screen right now.
static NearField::Frame nearFrame(float time) {
    const Planet& p = dominantPlanet();
    NearField::Frame f;
    f.viewAngle = atan2d(app.view.focusY - p.center.y, app.view.focusX - p.center.x);
    float halfDiag = 0.5f * sqrtf((float)app.width * app.width + (float)app.height * app.height);
    f.halfSpanDeg = halfDiag / app.view.scale / (p.baseRadius > 1.0f ? p.baseRadius : 1.0f) * RAD2DEG * 1.15f;
    f.time = time;
    f.sway = (float)app.swayClock;
    f.toSun = (app.planets[app.sunIdx].center - p.center).normalize();
    f.strength = surfaceDressing();
    f.px = 1.0f / app.view.scale;
    f.wind = gustAt(p, f.viewAngle) * worldWind(p).dir;
    // One light for the whole strip on screen (it spans a degree or two).
    groundLight(lightParams(p), cosd(f.viewAngle) * f.toSun.x + sind(f.viewAngle) * f.toSun.y, f.light);
    return f;
}

// The same for what grows in the caves (CaveField).
static CaveField::Frame caveFrame(float time) {
    const Planet& p = dominantPlanet();
    CaveField::Frame f;
    f.focus = Vec2(app.view.focusX, app.view.focusY);
    f.reach = 0.5f * sqrtf((float)app.width * app.width + (float)app.height * app.height) / app.view.scale * 1.1f;
    f.time = time;
    float viewAngle = atan2d(app.view.focusY - p.center.y, app.view.focusX - p.center.x);
    Vec2 toSun = (app.planets[app.sunIdx].center - p.center).normalize();
    groundLight(lightParams(p), cosd(viewAngle) * toSun.x + sind(viewAngle) * toSun.y, f.light);
    f.inside = app.inHole;
    f.holeFloor = gDebug.holeFloor;
    f.holeDepth = gDebug.holeDepth;
    f.strength = app.dominantIdx == app.activeFieldIdx ? surfaceDressing() : 0.0f;
    return f;
}

static void spawnParticle(Vec2 world, Vec2 vel, float life, float size, const float* col, int mode) {
    if (app.particles.size() > 400) return;
    App::Particle q;
    q.local = world - dominantPlanet().center;
    q.vel = vel;
    q.life = q.maxLife = life;
    q.size = size;
    q.r = col[0]; q.g = col[1]; q.b = col[2];
    q.mode = mode;
    app.particles.push_back(q);
}

// ---- Water effects ----------------------------------------------------------
// Things are drawn on the walking line, NearField::WALK_DROP below where they
// physically are, and so is the water round them (see kWaterFrag): on screen
// its surface meets a wader, a swimmer or a floating hull at this radius.
static float drawnWaterline(const Planet& p) { return p.seaRadius() - NearField::WALK_DROP; }

// The color of spray and ripples: the water's own, most of the way to white,
// in the light of the hour at that spot.
static void sprayColor(const Planet& p, Vec2 world, float out[3]) {
    Vec2 up = (world - p.center).normalize();
    Vec2 toSun = (app.planets[app.sunIdx].center - p.center).normalize();
    float light[3];
    groundLight(lightParams(p), up.dot(toSun), light);
    for (int k = 0; k < 3; k++) {
        float v = (p.look.water[k] * 0.35f + 0.65f) * light[k];
        out[k] = v > 1.0f ? 1.0f : v;
    }
}

// A bubble let go at a (drawn) point under water: it wobbles up and is gone at
// the surface.
static void spawnBubble(const Planet& p, Vec2 drawn, float size) {
    float col[3];
    sprayColor(p, drawn, col);
    Vec2 up = (drawn - p.center).normalize();
    Vec2 side(-up.y, up.x);
    spawnParticle(drawn, up * (0.25f + fxRand() * 0.35f) + side * ((fxRand() - 0.5f) * 0.5f),
                  1.6f + fxRand() * 1.6f, size, col, 5);
}

// A ring spreading on the water over a (drawn or physical) point.
static void spawnRipple(const Planet& p, Vec2 over, float size) {
    float col[3];
    sprayColor(p, over, col);
    Vec2 up = (over - p.center).normalize();
    spawnParticle(p.center + up * drawnWaterline(p), Vec2(0, 0), 0.9f + fxRand() * 0.4f, size, col, 6);
}

// Something has hit the water at `at`, moving at `vel` (relative to the
// world): spray thrown up and out from where it went in, and rings.
static void splashDown(const Planet& p, Vec2 at, Vec2 vel, float size) {
    float col[3];
    sprayColor(p, at, col);
    Vec2 up = (at - p.center).normalize();
    Vec2 side(-up.y, up.x);
    Vec2 where = p.center + up * (drawnWaterline(p) + 1.0f);
    float speed = vel.length();
    int count = (int)(6.0f + speed * 5.0f + size * 0.4f);
    if (count > 46) count = 46;
    float kick = 1.4f + (speed < 8.0f ? speed : 8.0f) * 0.45f;
    for (int i = 0; i < count; i++) {
        // Mostly fine drops thrown wide; a few heavier ones that go less far.
        bool heavy = fxRand() < 0.25f;
        float lift = 0.5f + fxRand() * 0.8f, fan = (fxRand() - 0.5f) * 2.2f;
        float sp = kick * (0.5f + fxRand() * 0.9f) * (heavy ? 0.7f : 1.0f);
        spawnParticle(where + side * ((fxRand() - 0.5f) * size * 2.0f),
                      (up * lift + side * fan) * sp + side * (vel.dot(side) * 0.25f),
                      0.55f + fxRand() * 0.6f, heavy ? 1.5f + fxRand() * 0.9f : 0.7f + fxRand() * 0.7f, col, 4);
    }
    spawnRipple(p, at, size * 0.45f);
    spawnRipple(p, at + side * (size * 0.3f), size * 0.2f);
}

// ============================================================================
// What you own (docs/gameplay.md): the suit's pack, the ship's hold, credits.
// ============================================================================
static void noteHeld(int id) {
    if (id >= 0 && id < 32) app.everHeld |= 1u << id;
}

// Put up to `amount` of an item in the pack (or, with `toHold`, the hold);
// returns how many went in. Tells the page (pickup feed + panel refresh).
// Kit goes on the item bar: as many as you may carry of it, never in the hold.
static int addItem(int id, int amount, bool toHold = false) {
    if (id < 0 || id >= App::ITEM_COUNT || amount <= 0) return 0;
    bool kit = Items::isKit(id);
    if (kit) toHold = false;
    int n = std::min(amount, kit ? Items::def(id).carry - app.pack[id] : toHold ? holdRoom() : packRoom());
    if (n <= 0) return 0;
    (toHold ? app.hold : app.pack)[id] += n;
    noteHeld(id);
    app.inventoryDirty = true;
    EM_ASM({ if (window.notifyPickup) window.notifyPickup($0, $1); }, id, n);
    return n;
}

// The inventory item a resource (NearField::Yield::resource) goes to: 0
// carbon, 1 ferrite, 2 the crystal of this kind of world, and from 3 the
// caves' own (calcite, glowcap, gold).
static int resourceItem(const Planet& p, int resource) {
    if (resource == 2) return 2 + p.archetype;
    if (resource >= 3) return App::ITEM_CAVE + (resource - 3);
    return resource;
}

static void addCredits(int amount) {
    if (amount == 0) return;
    app.credits += amount;
    app.creditsDirty = true;
    EM_ASM({ if (window.notifyCredits) window.notifyCredits($0); }, amount);
}

// The ship is parked on the world you are on, within `reach` of a point.
static bool shipParkedNear(Vec2 world, float reach) {
    return app.state == LANDED && app.stuckIdx == app.dominantIdx && app.fetchT <= 0.0f &&
           dist(world.x, world.y, app.lander.pos.x, app.lander.pos.y) < reach;
}
// A trader deals with the whole hold when the ship is parked this close to
// the stall; otherwise only with what you carry (decision 6).
static constexpr float HOLD_REACH = 600.0f;
static bool holdAtPost(int post) {
    const Planet& p = dominantPlanet();
    if (post < 0 || post >= (int)p.outposts.size()) return false;
    return shipParkedNear(Outposts::ground(p, p.outposts[post]), HOLD_REACH);
}
// At the ship: aboard it (parked), or on foot beside it.
static bool atShip() {
    if (app.state != LANDED) return false;
    if (!app.spacewalking) return true;
    return app.fetchT <= 0.0f &&
           dist(app.astronaut.pos.x, app.astronaut.pos.y, app.lander.pos.x, app.lander.pos.y) <
               app.lander.radius * 4.0f;
}
static int haveItem(int id, bool withHold) {
    return app.pack[id] + (withHold ? app.hold[id] : 0);
}
// Take `n` of an item, the pack first, then the hold.
static void takeItem(int id, int n, bool withHold) {
    int a = std::min(n, app.pack[id]);
    app.pack[id] -= a;
    n -= a;
    if (withHold && n > 0) app.hold[id] -= std::min(n, app.hold[id]);
    app.inventoryDirty = true;
}

// Boarding the ship: everything but the carbon (your air) and your kit goes
// in the hold, as much as it takes.
static void storePack() {
    int moved = 0;
    for (int i = 0; i < App::ITEM_COUNT; i++) {
        if (Items::def(i).stays) continue;
        int n = std::min(app.pack[i], holdRoom());
        app.pack[i] -= n;
        app.hold[i] += n;
        moved += n;
    }
    if (moved > 0) {
        app.inventoryDirty = true;
        notice("Stored " + std::to_string(moved) + " in the hold");
    }
    if (itemTotal(app.pack) - app.pack[Trade::CARBON] > 0) notice("The hold is full");
}

// The home world's moon (the system generator always gives it one), or -1.
static int homeMoon() {
    for (int i = 0; i < (int)app.planets.size(); i++)
        if (app.planets[i].orbitParent == app.homeIdx) return i;
    return -1;
}
// A body whose crystal is `item`, for "where is it found": the home moon for
// the moons' crystal, else the first planet of that kind. -1 = none here.
static int bodyWith(int item) {
    if (item == app.sys.moon && homeMoon() >= 0) return homeMoon();
    for (int i = 0; i < (int)app.planets.size(); i++)
        if (!app.planets[i].isSun && Trade::crystalOf(app.planets[i].archetype) == item) return i;
    return -1;
}
static bool isMoon(int idx) {
    const Planet& p = app.planets[idx];
    return p.orbitParent >= 0 && !app.planets[p.orbitParent].isSun;
}

// ============================================================================
// Trading with the locals. The posts and their people are Outposts' (where
// they are, how they look); the prices and the equipment ladder are Trade's;
// this is the till: the open panel, the money, and what the page's Sell / Buy
// / Build buttons call. The panel itself is shell.html's.
// ============================================================================

// On foot, would E trade rather than board the ship? Whichever is nearer,
// when both are in reach.
static bool wouldTrade() {
    if (!app.spacewalking || app.nearPost < 0) return false;
    const Planet& p = dominantPlanet();
    if (app.nearPost >= (int)p.outposts.size()) return false;
    Vec2 g = Outposts::ground(p, p.outposts[app.nearPost]);
    Vec2 a = app.astronaut.pos;
    float postDist = dist(a.x, a.y, g.x, g.y);
    float shipDist = dist(a.x, a.y, app.lander.pos.x, app.lander.pos.y);
    return shipDist >= app.lander.radius * 4.0f || postDist <= shipDist;
}

// Flares, made to order at any post: FLARE_MAKE of them from FLARE_CARBON
// carbon, FLARE_FERRITE ferrite and FLARE_CREDITS credits. Returns how many
// you got (0 if you cannot pay or carry no more).
static constexpr int FLARE_MAKE = 3, FLARE_CARBON = 2, FLARE_FERRITE = 1, FLARE_CREDITS = 10;
// ...and a room (see "Rooms"): credits, ferrite, calcite. Dear on purpose
// (the user, 2026-11-30: "expensive so we don't get too much clutter").
static constexpr int MAKE_ROOM[3] = {600, 20, 10};
// ---- What the traders offer -------------------------------------------------
// Not everything at once. A new player at their first post saw nine things
// to build, eight of them from materials they had never seen. (The user,
// 2026-11-30: "the initial amount of items in the shop is a little
// overwhelming. We should keep it simple and add more items as they hit
// different milestones.") So the shop opens with the one thing the objective
// line is asking for, and each step up the ladder puts the next few things on
// the shelf:
//   0  to begin with                       Drill beam (the beam's digging)
//   1  Cutter I built (the caves are open)  seals, pack, jetpack cell; flares
//   2  Seals I built (the moon is in reach) fuel tank, cargo bay
//   3  landed on the moon, or its crystal   Collector (the beam's collecting), scanner
//   4  Laser II, gold, or another planet    the star drive
// Whatever you already own some of is always offered. And while the ship is
// broken (-1), nothing but the mending (REPAIR_TILE): one thing at a time.
static int shopStage() {
    if (app.broken > 0) return -1;
    if ((app.flags & App::F_PLANET) || ((app.everHeld >> Trade::GOLD) & 1u) || app.upgrades[Trade::Laser] >= 1) return 4;
    if ((app.flags & App::F_MOON) || ((app.everHeld >> app.sys.moon) & 1u)) return 3;
    if (app.upgrades[Trade::Seals] >= 1) return 2;
    if (app.upgrades[Trade::Cutter] >= 1) return 1;
    return 0;
}
static bool offered(int upgrade) {
    //                                          tank cargo drive seals pack jet cutter laser scanner
    static const int stage[Trade::UPGRADES] = {2,   2,    4,    1,    1,   1,  0,     3,    3};
    return app.upgrades[upgrade] > 0 || shopStage() >= stage[upgrade];
}
static bool flaresOffered() { return shopStage() >= 1 || app.pack[Items::FLARE] > 0; }
// What brings the next things to the shelf (empty once it is all there).
static std::string shopNext() {
    int moon = homeMoon();
    switch (shopStage()) {
        case -1: return "The traders build more once your ship is mended.";
        case 0: return "The traders build more once you have Drill beam I.";
        case 1: return "More to build once you have Seals I.";
        case 2: return "More to build once you have landed on " +
                       (moon >= 0 ? displayName(app.planets[moon]) : std::string("the moon")) + ".";
        case 3: return "One more thing to build once you have Collector II.";
        default: return std::string();
    }
}

// Rooms, made to order like the flares, and dear (ROOM_* with the rooms).
static bool roomsOffered() { return shopStage() >= 1 || app.pack[Items::ROOM] > 0 || ((app.everHeld >> Items::ROOM) & 1u); }
static bool canMakeRoom(bool hold);
static bool canMakeFlares(bool hold) {
    return app.pack[Items::FLARE] < Items::def(Items::FLARE).carry && app.credits >= FLARE_CREDITS &&
           haveItem(Trade::CARBON, hold) >= FLARE_CARBON && haveItem(Trade::FERRITE, hold) >= FLARE_FERRITE;
}
static bool canMakeRoom(bool hold) {
    return app.pack[Items::ROOM] < Items::def(Items::ROOM).carry && app.credits >= MAKE_ROOM[0] &&
           haveItem(Trade::FERRITE, hold) >= MAKE_ROOM[1] && haveItem(Trade::CALCITE, hold) >= MAKE_ROOM[2];
}
// Your ship, brought to the post (the user, 2026-11-27: "You should be able
// to pay to retrieve your ship from a station"). When it is parked out of
// reach of the stall, a trader has it fetched for FETCH_CREDITS: the locals
// lower it out of the sky onto the open end of the post's paving (FETCH_PAD
// along from the stall, past the lantern mast: in view from the stall),
// over FETCH_TIME seconds, with everything aboard as it was — the hold, the
// cows, the fuel.
static constexpr int FETCH_CREDITS = 40;
static constexpr float FETCH_TIME = 3.2f;
static constexpr float FETCH_HEIGHT = 520.0f;       // how far up it starts
static constexpr float FETCH_PAD = 135.0f;          // along the ground from the stall to where it is set down
static constexpr float POST_PARK = 330.0f;          // ...and to where a rescue sets you down (the other side, clear of the paving)
// Is the ship somewhere it can be fetched from (parked on this world, you
// out on foot, not already in reach of the post or on its way)?
static bool shipToFetch(int post) {
    return app.spacewalking && app.state == LANDED && app.stuckIdx == app.dominantIdx && app.fetchT <= 0.0f &&
           !holdAtPost(post);
}
// While the ship is broken (see "The ship comes down broken"): the mending
// as an Equipment tile, what the trader says about it, the Mend button, and
// the post whose trader has just mended it (they say so till the panel shuts).
static constexpr int MEND_FERRITE = 5;          // what the hull takes
static constexpr int MEND_CALCITE = 5;          // ...and the engine
static constexpr int REPAIR_TILE = 99;          // the mending, as a tile on the Upgrades tab (the page: UPGRADES[99])
static std::string repairTile(bool hold);
static int mendTalk(bool hold);
static int mendShip();
static int gMendedAt = -1;
// The blade, given (see "The blade, given"): the hull's mending leaves it
// to be taken, and it is shown when the trade panel shuts.
static bool gGiftPending = false;
static float gGiftT = -1.0f;                    // seconds into the showing (-1 = not showing)
static void beginGift();
// What a trader has marked for you ("Show me where": see Waypoints), and
// how many of it you were short of; -1 for nothing.
static int gWayAsk = -1, gWayNeed = 0;
// ...and where the waypoint is now (resolved there).
struct WayFix {
    int goal = -1;
    int planet = -1;        // the world it is on (-1: nothing to point at)
    Vec2 local;             // where on it, planet-local
    bool world = false;     // the whole world: fly there
    bool cave = false;      // in a cave, or under the ground
    std::string label;      // what the tag says
};
static WayFix gWay;
// Send the open panel its contents: who you are dealing with, whether the
// hold is in reach, what they pay for each thing you have, the equipment
// they can build (recipes with have / need), the goods they sell, and where
// each of the system's crystals is found.
static void pushTrade() {
    if (app.tradePost < 0) return;
    Planet& p = dominantPlanet();
    if (app.tradePost >= (int)p.outposts.size()) { app.tradePost = -1; return; }
    Planet::Outpost& o = p.outposts[app.tradePost];
    bool hold = holdAtPost(app.tradePost);
    auto num = [](int v) { return std::to_string(v); };
    std::string j = "{\"keeper\":\"" + o.keeper + "\",\"world\":\"" + displayName(p) + "\",\"say\":\"" +
                    Outposts::phrase(o) + "\",\"line\":" + num((int)(o.seed % 9973u)) +
                    ",\"want\":" + num(Trade::wanted(p, o)) + ",\"credits\":" + num(app.credits) +
                    ",\"hold\":" + num(hold ? 1 : 0) + ",\"sell\":[";
    bool first = true;
    auto sellRow = [&](int id, int inPack, int inHold) {
        if (inPack + inHold <= 0) return;
        j += std::string(first ? "" : ",") + "{\"id\":" + num(id) + ",\"pack\":" + num(inPack) + ",\"hold\":" +
             num(inHold) + ",\"p\":" + num(Trade::sellPrice(p, o, id)) + ",\"t\":" + num(Trade::trend(p, o, id)) + "}";
        first = false;
    };
    for (int i = 0; i < Items::MATERIALS; i++) sellRow(i, app.pack[i], hold ? app.hold[i] : 0);
    if (hold) sellRow(Trade::COW, 0, app.cargo);
    j += "],\"up\":[";
    bool firstUp = true;
    if (app.broken > 0) {
        j += repairTile(hold);
        firstUp = false;
    }
    for (int u = 0; u < Trade::UPGRADES; u++) {
        if (!offered(u)) continue;              // (not on the shelf yet: shopStage)
        int lvl = app.upgrades[u], mx = Trade::maxLevel(u);
        Trade::Recipe r = Trade::recipe(u, lvl, app.sys);
        bool can = lvl < mx && app.credits >= r.credits;
        std::string mats;
        for (int k = 0; k < r.matCount; k++) {
            int have = haveItem(r.mats[k].item, hold);
            can = can && have >= r.mats[k].count;
            mats += std::string(k ? "," : "") + "{\"id\":" + num(r.mats[k].item) + ",\"need\":" +
                    num(r.mats[k].count) + ",\"have\":" + num(have) + ",\"known\":" +
                    num((app.everHeld >> r.mats[k].item) & 1u) + "}";
        }
        j += std::string(firstUp ? "" : ",") + "{\"id\":" + num(u) + ",\"lvl\":" + num(lvl) + ",\"max\":" + num(mx) +
             ",\"cr\":" + num(r.credits) + ",\"can\":" + num(can ? 1 : 0) + ",\"now\":" +
             num(Trade::effect(u, lvl)) + ",\"next\":" + num(Trade::effect(u, lvl + 1)) + ",\"mats\":[" + mats + "]}";
        firstUp = false;
    }
    j += "],\"more\":\"" + shopNext() + "\",\"goods\":[";
    for (int s = 0; s < Trade::GOODS; s++) {
        j += std::string(s ? "," : "") + "{\"slot\":" + num(s) + ",\"id\":" + num(Trade::goodsItem(p, o, s)) +
             ",\"stock\":" + num(Trade::goodsStock(o, s)) + ",\"p\":" + num(Trade::goodsPrice(p, o, s)) + "}";
    }
    j += "],\"found\":[";
    for (int k = 0; k < app.sys.kindCount; k++) {
        int b = bodyWith(app.sys.kinds[k]);
        const Planet* bp = b >= 0 ? &app.planets[b] : nullptr;
        j += std::string(k ? "," : "") + "{\"id\":" + num(app.sys.kinds[k]) + ",\"body\":\"" +
             (bp ? (bp->discovered ? bp->name : std::string("an uncharted world")) : std::string("")) +
             "\",\"kind\":\"" + (bp ? bp->kind : std::string("")) + "\"}";
    }
    j += "],\"room\":" + num(packRoom() + (hold ? holdRoom() : 0));
    j += ",\"way\":" + num(gWayAsk) + ",\"intro\":" + num((app.flags & App::F_TALKED) ? 0 : 1);
    // The broken ship: what the trader says of it, and the pad or the keys.
    j += ",\"mend\":" + num(mendTalk(hold)) + ",\"broken\":" + num(app.broken) + ",\"mendF\":" + num(MEND_FERRITE) +
         ",\"mendC\":" + num(MEND_CALCITE) + ",\"pad\":" + num(Input::sticksUsed() ? 1 : 0) +
         ",\"gift\":" + num(gGiftPending ? 1 : 0);
    if (flaresOffered()) {
        j += ",\"flares\":{\"n\":" + num(app.pack[Items::FLARE]) + ",\"max\":" + num(Items::def(Items::FLARE).carry) + ",\"make\":" +
             num(FLARE_MAKE) + ",\"carbon\":" + num(FLARE_CARBON) + ",\"ferrite\":" + num(FLARE_FERRITE) +
             ",\"cr\":" + num(FLARE_CREDITS) + ",\"can\":" + num(canMakeFlares(hold) ? 1 : 0) + "}";
    }
    if (roomsOffered()) {
        j += ",\"roomKit\":{\"n\":" + num(app.pack[Items::ROOM]) + ",\"max\":" + num(Items::def(Items::ROOM).carry) +
             ",\"ferrite\":" + num(MAKE_ROOM[1]) + ",\"calcite\":" + num(MAKE_ROOM[2]) + ",\"cr\":" + num(MAKE_ROOM[0]) +
             ",\"haveF\":" + num(haveItem(Trade::FERRITE, hold)) + ",\"haveC\":" + num(haveItem(Trade::CALCITE, hold)) +
             ",\"can\":" + num(canMakeRoom(hold) ? 1 : 0) + "}";
    }
    // Fetching the ship: is it away, is it on its way, what it costs.
    j += ",\"fetch\":{\"away\":" + num(shipToFetch(app.tradePost) ? 1 : 0) + ",\"coming\":" +
         num(app.fetchT > 0.0f ? 1 : 0) + ",\"cr\":" + num(FETCH_CREDITS) + ",\"can\":" +
         num(shipToFetch(app.tradePost) && app.credits >= FETCH_CREDITS ? 1 : 0) + "}";
    // How full the pack and the hold are, and what the trader looks like
    // (Planet::Folk, and whether this post is one in the snow), for the
    // panel's portrait.
    j += ",\"pack\":[" + num(itemTotal(app.pack)) + "," + num(packSize()) + "],\"holdN\":[" +
         num(itemTotal(app.hold)) + "," + num(holdSize()) + "]";
    {
        const Planet::Folk& k = p.folk;
        auto c255 = [](float v) { return std::to_string((int)lroundf(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
        char shape[112];
        snprintf(shape, sizeof(shape), "\"girth\":%.3f,\"eyes\":%d,\"head\":%d,\"ant\":%d,\"helmet\":%d,\"snow\":%d",
                 k.girth, k.eyes, k.head, k.antennae, k.helmet ? 1 : 0, o.snow ? 1 : 0);
        j += ",\"folk\":{\"body\":[" + c255(k.body[0]) + "," + c255(k.body[1]) + "," + c255(k.body[2]) +
             "],\"accent\":[" + c255(k.accent[0]) + "," + c255(k.accent[1]) + "," + c255(k.accent[2]) + "]," +
             shape + "}";
    }
    j += infestTalk();
    j += "}";
    EM_ASM({ if (window.showTrade) window.showTrade(UTF8ToString($0)); }, j.c_str());
}

static void openTrade(int post) {
    Planet& p = dominantPlanet();
    if (post < 0 || post >= (int)p.outposts.size()) return;
    app.tradePost = post;
    p.outposts[post].met = true;
    infestThanks(post);
    pushTrade();
}

// The page: the trader's welcome has been heard out (or skipped).
extern "C" EMSCRIPTEN_KEEPALIVE void tradeIntroDone() {
    if (app.flags & App::F_TALKED) return;
    app.flags |= App::F_TALKED;
    saveGame();
    if (app.tradePost >= 0) pushTrade();
}
static void closeTrade() {
    gMendedAt = -1;
    gThanksPost = -1;
    if (app.tradePost < 0) return;
    app.tradePost = -1;
    EM_ASM({ if (window.hideTrade) window.hideTrade(); });
    if (gGiftPending) beginGift();
}

// A deal done: a few motes in the credits' teal pass between the trader and
// the player. It is also the post a rescue sets you down at, and the game
// saves.
static void dealDone(int sparkles) {
    Planet& p = dominantPlanet();
    const Planet::Outpost& o = p.outposts[app.tradePost];
    static const float teal[3] = {0.30f, 0.86f, 0.80f};
    Vec2 from = Outposts::traderHead(p, o);
    for (int i = 0; i < sparkles; i++) {
        float ang = fxRand() * 360.0f, sp = 1.0f + fxRand() * 2.4f;
        spawnParticle(from + Vec2(cosd(ang), sind(ang)) * (4.0f * fxRand()), Vec2(cosd(ang) * sp, sind(ang) * sp),
                      0.8f + fxRand() * 0.5f, 1.8f + fxRand() * 1.4f, teal, 1);
    }
    app.lastPostPlanet = app.dominantIdx;
    app.lastPostIdx = app.tradePost;
    saveGame();
    pushTrade();
}

// The panel's buttons. Each returns what it did and refreshes the panel.
//
// Sell to the post whose panel is open: `count` of `item` (an inventory id,
// or Trade::COW for a cow out of the ship's hold); count <= 0 = all of it;
// item < 0 = everything you have but the carbon. From the pack first, then
// the hold if the ship is parked close.
extern "C" EMSCRIPTEN_KEEPALIVE int tradeSell(int item, int count) {
    if (app.tradePost < 0) return 0;
    Planet& p = dominantPlanet();
    if (app.tradePost >= (int)p.outposts.size()) return 0;
    Planet::Outpost& o = p.outposts[app.tradePost];
    bool hold = holdAtPost(app.tradePost);
    int earned = 0;
    auto sell = [&](int id, int n) {
        int have = id == Trade::COW ? (hold ? app.cargo : 0) : haveItem(id, hold);
        if (n <= 0 || n > have) n = have;
        if (n <= 0) return;
        if (id == Trade::COW) app.cargo -= n;
        else takeItem(id, n, hold);
        earned += n * Trade::sellPrice(p, o, id);
    };
    if (item < 0) {
        for (int i = 0; i < Items::MATERIALS; i++) if (i != Trade::CARBON) sell(i, 0);
    } else if (item == Trade::COW || item < Items::MATERIALS) {
        sell(item, count);
    }
    if (earned <= 0) return 0;
    app.inventoryDirty = true;
    app.flags |= App::F_SOLD;
    addCredits(earned);
    dealDone(earned > 200 ? 10 : 6);
    return earned;
}

// Build the next level of an upgrade (Trade::Upgrade): its credits and its
// materials, from the pack first, then the hold if the ship is parked close.
extern "C" EMSCRIPTEN_KEEPALIVE int tradeBuyUpgrade(int id) {
    if (id == REPAIR_TILE) return mendShip();     // (the broken ship's mending: free, for the material)
    if (app.tradePost < 0 || id < 0 || id >= Trade::UPGRADES || !offered(id)) return 0;
    int level = app.upgrades[id];
    if (level >= Trade::maxLevel(id)) return 0;
    bool hold = holdAtPost(app.tradePost);
    Trade::Recipe r = Trade::recipe(id, level, app.sys);
    if (app.credits < r.credits) return 0;
    for (int k = 0; k < r.matCount; k++)
        if (haveItem(r.mats[k].item, hold) < r.mats[k].count) return 0;
    for (int k = 0; k < r.matCount; k++) takeItem(r.mats[k].item, r.mats[k].count, hold);
    addCredits(-r.credits);
    app.upgrades[id] = level + 1;
    applyUpgrades();
    // (A bigger tank is room for fuel, not fuel: that is made from carbon.)
    EM_ASM({ if (window.notifyUpgrade) window.notifyUpgrade($0, $1, $2); }, id, level + 1,
           Trade::effect(id, level + 1));
    dealDone(12);
    return 1;
}

// Buy `count` from a goods slot (as many as the stock, the money and the
// room allow): into the pack, and the hold when it is in reach.
extern "C" EMSCRIPTEN_KEEPALIVE int tradeBuyGoods(int slot, int count) {
    if (app.tradePost < 0 || slot < 0 || slot >= Trade::GOODS) return 0;
    Planet& p = dominantPlanet();
    if (app.tradePost >= (int)p.outposts.size()) return 0;
    Planet::Outpost& o = p.outposts[app.tradePost];
    bool hold = holdAtPost(app.tradePost);
    int stock = Trade::goodsStock(o, slot), price = Trade::goodsPrice(p, o, slot);
    int room = packRoom() + (hold ? holdRoom() : 0);
    count = std::min(std::min(count, stock), room);
    if (price > 0 && count > app.credits / price) count = app.credits / price;
    if (count <= 0) {
        if (room <= 0) notice(hold ? "No room in the pack or the hold" : "No room in the pack");
        return 0;
    }
    o.stock[slot] -= count;
    Net::op(5, app.dominantIdx, app.tradePost, slot, o.stock[slot]);
    addCredits(-count * price);
    int item = Trade::goodsItem(p, o, slot);
    int put = addItem(item, count);
    if (put < count) addItem(item, count - put, true);
    dealDone(6);
    return count;
}

extern "C" EMSCRIPTEN_KEEPALIVE int tradeMakeFlares() {
    if (app.tradePost < 0 || !flaresOffered()) return 0;
    bool hold = holdAtPost(app.tradePost);
    if (!canMakeFlares(hold)) return 0;
    takeItem(Trade::CARBON, FLARE_CARBON, hold);
    takeItem(Trade::FERRITE, FLARE_FERRITE, hold);
    addCredits(-FLARE_CREDITS);
    int got = addItem(Items::FLARE, FLARE_MAKE);
    dealDone(6);
    return got;
}

extern "C" EMSCRIPTEN_KEEPALIVE int tradeMakeRoom() {
    if (app.tradePost < 0 || !roomsOffered()) return 0;
    bool hold = holdAtPost(app.tradePost);
    if (!canMakeRoom(hold)) return 0;
    takeItem(Trade::FERRITE, MAKE_ROOM[1], hold);
    takeItem(Trade::CALCITE, MAKE_ROOM[2], hold);
    addCredits(-MAKE_ROOM[0]);
    int got = addItem(Items::ROOM, 1);
    dealDone(10);
    return got;
}

// Have the ship brought to the post whose panel is open (see FETCH_CREDITS).
// It is moved to its place beside the post at once and held up in the sky;
// the LANDED step lowers it (app.fetchT). Returns 1 if it is on its way.
extern "C" EMSCRIPTEN_KEEPALIVE int tradeFetchShip() {
    if (app.tradePost < 0) return 0;
    Planet& p = dominantPlanet();
    if (app.tradePost >= (int)p.outposts.size()) return 0;
    if (!shipToFetch(app.tradePost) || app.credits < FETCH_CREDITS) return 0;
    const Planet::Outpost& o = p.outposts[app.tradePost];
    float angle = o.angle + FETCH_PAD / (p.baseRadius * DEG2RAD);
    Vec2 out(cosd(angle), sind(angle));
    Lander& l = app.lander;
    l.stopIgnition();
    l.pos = p.center + out * (p.visibleRadius(angle) + 6.0f);
    l.rotation = l.targetRotation = angle + 90.0f;
    l.vel = p.orbitVel;
    l.land(p);
    app.fetchT = FETCH_TIME;
    addCredits(-FETCH_CREDITS);
    notice(o.keeper + "'s people are bringing your ship over");
    dealDone(8);
    return 1;
}

extern "C" EMSCRIPTEN_KEEPALIVE void tradeClose() { closeTrade(); }

// The inventory panel's buttons: move `count` (<= 0: all) of an item from
// the pack (0), the hold (1) or this world's store (2) to another of them —
// the hold only at the ship, the store only in a room of yours — or drop it
// (to = -1). Returns how many moved. Materials only: kit stays on the item bar.
static bool inMyRoom();     // (defined with the rooms)
static int* storeHere();
static int storeRoomHere();
extern "C" EMSCRIPTEN_KEEPALIVE int invMove(int item, int from, int to, int count) {
    if (item < 0 || item >= Items::MATERIALS || from < 0 || from > 2 || to > 2) return 0;
    auto reach = [](int where) { return where == 0 || (where == 1 ? atShip() : inMyRoom()); };
    auto bin = [](int where) { return where == 0 ? app.pack : where == 1 ? app.hold : storeHere(); };
    auto room = [](int where) { return where == 0 ? packRoom() : where == 1 ? holdRoom() : storeRoomHere(); };
    if (from == 2 && !reach(2)) return 0;
    int* src = bin(from);
    if (count <= 0 || count > src[item]) count = src[item];
    if (to >= 0) {
        if (to == from || !reach(from) || !reach(to)) return 0;
        count = std::min(count, room(to));
        if (count > 0) bin(to)[item] += count;
    }
    if (count <= 0) return 0;
    src[item] -= count;
    app.inventoryDirty = true;
    if (app.tradePost >= 0) pushTrade();
    if (from == 2 || to == 2) saveGame();
    return count;
}

// ============================================================================
// Keeping it (decision 8): the game saves itself on landing, on every trade,
// on boarding, on a new level, and after anything that costs you something.
// A save is one JSON object in localStorage ("visitor:save"), a field a name:
//   v          SAVE_VERSION        seed      the system it is in
//   jumps, credits, flags, everHeld, cows, xp
//   post       [world, post] you last traded at (-1s: none)
//   park       the world the ship is parked on (-1: drop in fresh, as just
//              after a jump), parkAngle where on it (degrees)
//   upgrades   a level per Trade upgrade id
//   pack, hold a count per material id (Items::MATERIALS)
//   worlds     per world [discovered | visited << 1, then per post: stock0,
//              stock1, met] (left out just after a jump)
//   flares, fuel (the tank), rooms (the modules you carry)
//   home       your stores and your rooms in this system (homeNumbers)
// A field the save does not have reads as its default (svNum), so a new
// thing to keep is a new name, and an older save still loads: no new version
// for that. Ids in the arrays never change meaning; new ones go at the end.
// The systems you have left are kept beside it, per seed, by the page
// (rememberSystem; shell.html: galaxy), with the names you gave there.
// What has been dug is not saved; what has been built is.
// ============================================================================
// The version: a save of any other is dropped (shell.html keeps the same
// number and clears the old save and what goes with it), so a new one starts
// every player over. 2 (2026-12-05): so the people who played early get the
// tutorial. 3 (the same day): the save became named fields (it was a flat
// array of numbers read by position, which a new field could only go on the
// end of), and keeps your XP.
static constexpr int SAVE_VERSION = 3;

// Where a rescue sets you down: by the last post you traded at, or the home
// world's first post if you never have — or if that post is on a world with
// nothing growing (a moon): you are set down with only startFuel, and with no
// carbon to be had there, you could never leave.
static void rescueSpot(int& planet, float& angle) {
    planet = app.lastPostPlanet;
    int post = app.lastPostIdx;
    if (planet < 0 || planet >= (int)app.planets.size() || post < 0 ||
        post >= (int)app.planets[planet].outposts.size() ||
        app.planets[planet].look.floraDensity <= 0.0f) {
        planet = app.homeIdx;
        post = app.planets[planet].outposts.empty() ? -1 : 0;
    }
    const Planet& p = app.planets[planet];
    angle = post >= 0 ? p.outposts[post].angle - POST_PARK / (p.baseRadius * DEG2RAD) : -90.0f;
}

static std::string saveText(unsigned int seed, bool arriving) {
    // (Numbers only: a field is "name":number or "name":[numbers, or arrays].)
    std::string j = "{";
    auto key = [&](const char* k) { j += (j.size() > 1 ? ",\"" : "\"") + std::string(k) + "\":"; };
    auto put = [&](const char* k, long long n) { key(k); j += std::to_string(n); };
    auto putF = [&](const char* k, double x) {
        char b[48];
        snprintf(b, sizeof(b), "%.3f", x);
        key(k);
        j += b;
    };
    auto list = [](const std::vector<long long>& v) {
        std::string t = "[";
        for (size_t i = 0; i < v.size(); i++) t += (i ? "," : "") + std::to_string(v[i]);
        return t + "]";
    };
    auto putList = [&](const char* k, const std::vector<long long>& v) { key(k); j += list(v); };
    put("v", SAVE_VERSION);
    put("seed", seed);
    put("jumps", app.jumps);
    put("credits", app.credits);
    put("flags", app.flags);
    put("everHeld", app.everHeld);
    put("cows", app.cargo);
    put("xp", app.xp);
    put("dirt", app.dirt);
    put("dirtEver", app.dirtEver ? 1 : 0);
    put("broken", app.broken);
    int park = -1;
    float angle = 0.0f;
    if (!arriving) {
        if (app.state == LANDED) {
            park = app.stuckIdx;
            const Planet& p = app.planets[park];
            angle = atan2d(app.lander.pos.y - p.center.y, app.lander.pos.x - p.center.x);
        } else {
            rescueSpot(park, angle);
        }
    }
    putList("post", {arriving ? -1 : app.lastPostPlanet, arriving ? -1 : app.lastPostIdx});
    put("park", park);
    putF("parkAngle", angle);
    std::vector<long long> v;
    for (int i = 0; i < Trade::UPGRADES; i++) v.push_back(app.upgrades[i]);
    putList("upgrades", v);
    v.clear();
    for (int i = 0; i < Items::MATERIALS; i++) v.push_back(app.pack[i]);
    putList("pack", v);
    v.clear();
    for (int i = 0; i < Items::MATERIALS; i++) v.push_back(app.hold[i]);
    putList("hold", v);
    put("flares", app.pack[Items::FLARE]);
    put("rooms", app.pack[Items::ROOM]);
    if (arriving) {
        // No worlds yet (this system's are in the page's memory: rememberSystem),
        // and the tank as it came through the jump. No stores or rooms of yours
        // there yet (if you have been before, they are in the page's memory of it).
        putF("fuel", std::min(std::max(app.lander.fuel, gDebug.startFuel), maxFuel()));
    } else {
        key("worlds");
        j += "[";
        for (size_t w = 0; w < app.planets.size(); w++) {
            const Planet& p = app.planets[w];
            v.assign(1, (p.discovered ? 1 : 0) | (p.visited ? 2 : 0) | infestBits(p));
            for (const Planet::Outpost& o : p.outposts) {
                v.push_back(o.stock[0]);
                v.push_back(o.stock[1]);
                v.push_back(o.met ? 1 : 0);
            }
            j += (w ? "," : "") + list(v);
        }
        j += "]";
        putF("fuel", park >= 0 && app.state == LANDED ? app.lander.fuel : gDebug.startFuel);
        v.clear();
        homeNumbers(v);
        putList("home", v);
    }
    return j + "}";
}

static void saveGame() {
    if (app.titleOpen || app.jumpTime >= 0.0f) return;
    std::string s = saveText(app.system.seed, false);
    EM_ASM({ try { localStorage.setItem('visitor:save', UTF8ToString($0)); } catch (e) {} }, s.c_str());
    rememberSystem();
    saveExplored();
}

// Read the stored save into window.SAVE_OBJ; true when there is one for
// this system.
static bool readSave() {
    return EM_ASM_INT({
        try {
            var t = localStorage.getItem('visitor:save');
            if (!t) return 0;
            var o = JSON.parse(t);
            if (!o || typeof o !== 'object' || Array.isArray(o) || o.v !== $1) return 0;
            window.SAVE_OBJ = o;
            return (o.seed >>> 0) === ($0 >>> 0) ? 1 : 0;
        } catch (e) { return 0; }
    }, app.system.seed, SAVE_VERSION) != 0;
}
// A field of it, or `def` when the save has none (an older save, or junk).
// In an array: element i (-1: the field itself); in an array of arrays:
// element k of element i. svLen: an array field's length, or -1.
static double svNum(const char* k, double def, int i = -1, int at = -1) {
    return EM_ASM_DOUBLE({
        var o = window.SAVE_OBJ;
        var x = o ? o[UTF8ToString($0)] : undefined;
        if ($2 >= 0) x = Array.isArray(x) ? x[$2] : undefined;
        if ($3 >= 0) x = Array.isArray(x) ? x[$3] : undefined;
        return typeof x === 'number' && isFinite(x) ? x : $1;
    }, k, def, i, at);
}
static int svLen(const char* k, int i = -1) {
    return EM_ASM_INT({
        var o = window.SAVE_OBJ;
        var x = o ? o[UTF8ToString($0)] : undefined;
        if ($1 >= 0) x = Array.isArray(x) ? x[$1] : undefined;
        return Array.isArray(x) ? x.length : -1;
    }, k, i);
}

// Put the ship down, parked, on a world at an angle — on the ground, or
// afloat — with `fuel` in the tank, the player aboard.
static void parkShip(int idx, float angle, float fuel) {
    if (idx < 0 || idx >= (int)app.planets.size() || app.planets[idx].isSun) { idx = app.homeIdx; angle = -90.0f; }
    Planet& p = app.planets[idx];
    Vec2 out(cosd(angle), sind(angle));
    gShipBlown = false;
    gCrashT = -1.0f;
    closeTrade();
    app.fetchT = 0.0f;
    app.spacewalking = false;
    app.astronaut.active = false;
    app.lander.reset();
    app.lander.fuel = std::clamp(fuel, 0.0f, maxFuel());
    app.lander.pos = p.center + out * (p.visibleRadius(angle) + 6.0f);
    app.dominantIdx = app.stuckIdx = idx;
    updateActiveField();                      // the surface below comes from the live grid
    app.lander.pos = p.center + out * (p.visibleRadius(angle) + 6.0f);
    app.lander.rotation = app.lander.targetRotation = angle + 90.0f;
    app.lander.vel = p.orbitVel;
    app.lander.land(p);
    app.state = LANDED;
    app.warp = 1;
    app.mapMode = false;
    app.camAlt = 0.0f;
    app.particles.clear();
    app.crawlers.clear();
    app.bats.clear();
    app.suit = 1.0f;
    app.hits = maxHits();
    app.view.focusX = app.lander.pos.x;
    app.view.focusY = app.lander.pos.y;
    app.view.scale = gDebug.cameraGroundZoom;
    Vec2 g = app.lander.gravityAt(p, app.lander.pos);
    app.view.rotation = 90.0f - atan2d(g.y, g.x);
}

static void arriveInOrbit();   // (with the autopilot)
static void applySave() {
    auto num = [](const char* k, double def = 0.0) { return (long long)svNum(k, def); };
    app.jumps = (int)num("jumps");
    app.credits = (int)num("credits");
    app.flags = (unsigned int)num("flags");
    app.xp = std::max(0, (int)num("xp"));
    app.dirt = std::max(0, (int)num("dirt"));
    app.dirtEver = num("dirtEver") != 0 || app.dirt > 0;
    app.building = false;        // (before parkShip: the health you are put down with depends on the level)
    app.everHeld = (unsigned int)num("everHeld");
    app.broken = std::clamp((int)num("broken"), 0, 2);   // (none in a save from before the broken start: it flies)
    if (app.broken >= 2) app.toolMode = 0;                // (no blade yet)
    app.lastPostPlanet = (int)svNum("post", -1, 0);
    app.lastPostIdx = (int)svNum("post", -1, 1);
    int park = (int)num("park", -1);
    float angle = (float)svNum("parkAngle", 0.0);
    app.cargo = (int)num("cows");
    for (int k = 0; k < Trade::UPGRADES; k++)
        app.upgrades[k] = std::clamp((int)svNum("upgrades", 0, k), 0, Trade::maxLevel(k));
    for (int k = 0; k < App::ITEM_COUNT; k++) app.pack[k] = app.hold[k] = 0;
    app.stores.assign(app.planets.size(), {});
    for (int k = 0; k < Items::MATERIALS; k++) app.pack[k] = std::max(0, (int)svNum("pack", 0, k));
    for (int k = 0; k < Items::MATERIALS; k++) app.hold[k] = std::max(0, (int)svNum("hold", 0, k));
    // The worlds: what you have found and been to, and the posts' stock.
    if (svLen("worlds") == (int)app.planets.size()) {
        for (int w = 0; w < (int)app.planets.size(); w++) {
            Planet& p = app.planets[w];
            int bits = (int)svNum("worlds", 0, w, 0);
            p.discovered = p.isSun || (bits & 1);
            p.visited = (bits & 2) != 0;
            infestRecall(p, bits);
            int posts = std::max(0, svLen("worlds", w) - 1) / 3;
            for (int k = 0; k < posts && k < (int)p.outposts.size(); k++) {
                p.outposts[k].stock[0] = (int)svNum("worlds", 0, w, 1 + 3 * k);
                p.outposts[k].stock[1] = (int)svNum("worlds", 0, w, 2 + 3 * k);
                p.outposts[k].met = svNum("worlds", 0, w, 3 + 3 * k) != 0;
            }
        }
    }
    app.pack[Items::FLARE] = std::clamp((int)num("flares"), 0, Items::def(Items::FLARE).carry);
    if (app.pack[Items::FLARE] > 0) noteHeld(Items::FLARE);
    app.pack[Items::ROOM] = std::clamp((int)num("rooms"), 0, Items::def(Items::ROOM).carry);
    if (app.pack[Items::ROOM] > 0) noteHeld(Items::ROOM);
    float fuel = (float)svNum("fuel", 1e9);      // (none: a full tank)
    if (svLen("home") > 0) readHome([](int k) { return svNum("home", 0, k); }, 0);
    app.cargo = std::clamp(app.cargo, 0, maxCargo());
    app.inventoryDirty = true;
    app.creditsDirty = true;
    applyUpgrades();
    if (park >= 0) {
        parkShip(park, angle, fuel);
    } else {
        // Just arrived in this system: what you knew of it, if you have been
        // here before, and the tank as it came through the jump.
        recallSystem();
        startRun();
        app.lander.fuel = std::min(std::max(fuel, gDebug.startFuel), maxFuel());
        arriveInOrbit();
    }
    // Online: any room of mine the server's log lacks (built playing alone).
    publishRooms();
}

// The title screen's buttons: carry on from the save, or start over.
extern "C" EMSCRIPTEN_KEEPALIVE void gameStart(int carryOn) {
    if (carryOn && app.hasSave) {
        applySave();
        loadCharms();
        loadLost();
        loadExplored();
    } else {
        newGame();
        clearCharms();
        clearLost();
        clearExplored();
        EM_ASM({
            try { localStorage.removeItem('visitor:save'); } catch (e) {}
            if (window.shopForget) window.shopForget();     // (a new game: nothing at the traders has been seen)
        });
        app.hasSave = false;
    }
    app.titleOpen = false;
    // The galaxy map's memory gets this system (where you are counts as been
    // to), and the page brings in its names (yours, and the Atlas's online).
    rememberSystem();
    EM_ASM({ if (window.galaxy) window.galaxy.started($0 >>> 0); }, app.system.seed);
    // (Online: the nests my saved game knows to be gone, if the log does not.)
    tellNests();
}

// ============================================================================
// What failing costs (decision 7): what you carry, never what you have built.
// ============================================================================
static void onLanded() {
    Planet& p = dominantPlanet();
    p.discovered = true;
    app.flags |= App::F_LANDED;
    if (isMoon(app.dominantIdx)) app.flags |= App::F_MOON;
    else if (app.dominantIdx != app.homeIdx) app.flags |= App::F_PLANET;
    if (!p.visited) {
        p.visited = true;
        if (app.dominantIdx != app.homeIdx) {
            addCredits(150);
            showEvent("First landing: " + displayName(p), p.kind + "  \xc2\xb7  the locals pay 150 for your survey");
        }
    }
    saveGame();
}

// ============================================================================
// Dying, and coming back. From the user's board (notes.md, High, 2026-12-04):
//   "When you die you should drop your stuff but you can go back and pick it
//    up where you died."
//   "When you die your ship should regenerate you from your genetic code."
//   "We need to make ships blow up when they land at too high of a velocity."
// The rest is my call, unconfirmed: dying is the suit giving out on foot (a
// fall or a crawler takes the suit, so they end here too) and a ship coming
// down too fast. A ship that comes down slowly but tipped over, or on ground
// too steep, is wrecked whole as before (no one dies). Running dry and
// calling a rescue is not dying: the cargo is still lost then.
// ============================================================================

// ---- What you lost, where you lost it -----------------------------------------
// What you carried when you died stays where you fell: a capsule with a light
// over it, yours alone (the other players do not see it), kept between visits
// (in the browser, one list a system), until you walk up to it: what fits in
// the pack comes back to you, the rest waits. A ship's tractor beam (Space)
// over it takes it all into the hold, as far as the hold has room. A ship
// that blew up leaves its hold there too, and the pack.
struct Lost {
    int planet = -1;
    Vec2 local;                      // where it lies, from the world's center
    int items[Items::MATERIALS] = {0};
};
static std::vector<Lost> gLost;
static constexpr int   LOST_MAX = 6;          // the oldest goes when there would be more
static constexpr float LOST_REACH = 34.0f;    // walk this close and it is yours again
static constexpr float LOST_HEAP = 80.0f;     // dying this close to one of them adds to it
static float gLostFullAt = -100.0f;           // (when "the pack is full" was last said there)

static int lostTotal(const Lost& d) {
    int n = 0;
    for (int i = 0; i < Items::MATERIALS; i++) n += d.items[i];
    return n;
}
static void saveLost() {
    std::string s = "[";
    for (size_t k = 0; k < gLost.size(); k++) {
        const Lost& d = gLost[k];
        char buf[80];
        snprintf(buf, sizeof(buf), "%s%d,%.1f,%.1f", k ? "," : "", d.planet, d.local.x, d.local.y);
        s += buf;
        for (int i = 0; i < Items::MATERIALS; i++) s += "," + std::to_string(d.items[i]);
    }
    s += "]";
    EM_ASM({ try { localStorage.setItem('visitor:lost:' + ($0 >>> 0), UTF8ToString($1)); } catch (e) {} },
           app.system.seed, s.c_str());
}
static void loadLost() {
    gLost.clear();
    int n = EM_ASM_INT({
        var a = null;
        try { a = JSON.parse(localStorage.getItem('visitor:lost:' + ($0 >>> 0)) || 'null'); } catch (e) {}
        window.LOST_MEM = Array.isArray(a) ? a : null;
        return window.LOST_MEM ? window.LOST_MEM.length : 0;
    }, app.system.seed);
    auto at = [](int i) {
        return EM_ASM_DOUBLE({ var a = window.LOST_MEM; return a && $0 < a.length ? (+a[$0] || 0) : 0; }, i);
    };
    const int per = 3 + Items::MATERIALS;
    for (int k = 0; k + per <= n && (int)gLost.size() < LOST_MAX; k += per) {
        Lost d;
        d.planet = (int)at(k);
        d.local = Vec2((float)at(k + 1), (float)at(k + 2));
        for (int i = 0; i < Items::MATERIALS; i++) d.items[i] = std::max(0, (int)at(k + 3 + i));
        if (d.planet < 0 || d.planet >= (int)app.planets.size() || app.planets[d.planet].isSun || lostTotal(d) <= 0) continue;
        gLost.push_back(d);
    }
    EM_ASM({ window.LOST_MEM = null; });
}
// A new game: nothing lost anywhere.
static void clearLost() {
    gLost.clear();
    EM_ASM({
        try {
            for (var i = localStorage.length - 1; i >= 0; i--) {
                var k = localStorage.key(i);
                if (k && k.indexOf('visitor:lost:') === 0) localStorage.removeItem(k);
            }
        } catch (e) {}
    });
}
// Where something let go of at `world` comes to rest: on the rock straight
// below it (looked for 600 units down), else where it is.
static Vec2 restingPoint(const Planet& p, Vec2 world) {
    Vec2 up = (world - p.center).normalize();
    for (float k = 0.0f; k <= 600.0f; k += 2.0f)
        if (p.rockAt(world - up * k) > 0.0f) return world - up * std::max(0.0f, k - 3.0f);
    return world;
}
// Leave `a` (and `b`, if given) at a point of a world. False if there was
// nothing to leave.
static bool leaveLost(int planet, Vec2 world, const int* a, const int* b) {
    if (planet < 0 || planet >= (int)app.planets.size() || app.planets[planet].isSun) return false;
    Lost d;
    d.planet = planet;
    d.local = world - app.planets[planet].center;
    for (int i = 0; i < Items::MATERIALS; i++) d.items[i] = a[i] + (b ? b[i] : 0);
    if (lostTotal(d) <= 0) return false;
    for (Lost& o : gLost)
        if (o.planet == planet && (o.local - d.local).length() < LOST_HEAP) {
            for (int i = 0; i < Items::MATERIALS; i++) o.items[i] += d.items[i];
            saveLost();
            return true;
        }
    if ((int)gLost.size() >= LOST_MAX) gLost.erase(gLost.begin());
    gLost.push_back(d);
    saveLost();
    return true;
}
// Each frame: on foot beside one of them, take back what fits; the ship's
// beam over one takes it into the hold.
static void updateLost() {
    if (gLost.empty() || app.titleOpen) return;
    const Planet& p = dominantPlanet();
    bool changed = false;
    for (size_t k = 0; k < gLost.size();) {
        Lost& d = gLost[k];
        if (d.planet != app.dominantIdx) { k++; continue; }
        Vec2 world = p.center + d.local;
        int took = 0, before = lostTotal(d);
        if (app.spacewalking && (app.astronaut.pos - world).length() < LOST_REACH) {
            for (int i = 0; i < Items::MATERIALS; i++) {
                int n = addItem(i, d.items[i]);
                d.items[i] -= n;
                took += n;
            }
            if (lostTotal(d) > 0 && app.playTime - gLostFullAt > 6.0f) {
                gLostFullAt = app.playTime;
                notice("Your pack is full: the rest waits here (the ship's beam takes it all)");
            }
        } else if (!app.spacewalking && app.lander.beamOn && app.state == PLAYING &&
                   (pointInTriangle(world, app.lander.beamA, app.lander.beamB, app.lander.beamC) ||
                    (app.lander.pos - world).length() < 60.0f)) {
            for (int i = 0; i < Items::MATERIALS; i++) {
                int n = addItem(i, d.items[i], true);
                d.items[i] -= n;
                took += n;
            }
            if (lostTotal(d) > 0 && app.playTime - gLostFullAt > 6.0f) {
                gLostFullAt = app.playTime;
                notice("The hold is full: the rest waits here");
            }
        }
        if (took > 0) {
            changed = true;
            const float col[3] = {app.astronaut.livery.glow[0], app.astronaut.livery.glow[1], app.astronaut.livery.glow[2]};
            for (int j = 0; j < 14; j++) {
                float a = fxRand() * 360.0f, sp = 1.0f + 2.5f * fxRand();
                spawnParticle(world, Vec2(cosd(a), sind(a)) * sp, 0.4f + 0.4f * fxRand(), 1.2f + fxRand(), col, 0);
            }
        }
        if (lostTotal(d) <= 0) {
            if (before > 0) notice("You have it all back");
            gLost.erase(gLost.begin() + k);
            changed = true;
        } else {
            k++;
        }
    }
    if (changed) saveLost();
}
// The HUD: a tag at the edge of the screen the nearest of them on this world
// is past, while it is off the screen ("What you lost 1.2k >").
static int gLostHudKey = -2;
static void lostHint() {
    float along = 0.0f;
    bool show = false;
    const Planet& p = dominantPlanet();
    if (!app.titleOpen && !p.isSun && !app.mapMode && (app.spacewalking || app.state != PLAYING || app.lander.altitude < 6000.0f)) {
        Vec2 at = playerPos() - p.center;
        float here = atan2d(at.y, at.x), best = 1e12f;
        for (const Lost& d : gLost) {
            if (d.planet != app.dominantIdx) continue;
            float da = atan2d(d.local.y, d.local.x) - here;
            da -= 360.0f * roundf(da / 360.0f);
            float dd = da * DEG2RAD * p.baseRadius;
            Vec2 sc = worldToScreen(p.center + d.local);
            bool seen = fabsf(sc.x - app.width * 0.5f) < app.width * 0.5f - 20.0f && fabsf(sc.y - app.height * 0.5f) < app.height * 0.5f;
            if (fabsf(dd) < best) { best = fabsf(dd); along = dd; show = !seen; }
        }
    }
    float ad = fabsf(along);
    int bucket = ad < 1000.0f ? (int)(ad / 10.0f) : 100 + (int)(ad / 100.0f);
    int key = show ? bucket * 2 + (along > 0.0f ? 1 : 0) : -1;
    if (key == gLostHudKey) return;
    gLostHudKey = key;
    EM_ASM({ if (window.setLostHint) window.setLostHint($0, $1); }, along, show ? 1 : 0);
}
// Draw them: a capsule in your colours on the ground, a soft light pulsing
// round it, and a thin shaft of light straight up, to be seen from far off.
// Drawn over the dark (it is a light), inside an active world-space batch.
static void drawLost(Renderer2D& r, float time) {
    const Planet& p = dominantPlanet();
    const Livery& lv = app.astronaut.livery;
    float px = 1.0f / std::max(app.view.scale, 1e-4f);
    for (const Lost& d : gLost) {
        if (d.planet != app.dominantIdx) continue;
        Vec2 at = p.center + d.local, up = d.local.normalize(), side(-up.y, up.x);
        float pulse = 0.5f + 0.5f * sinf(time * 3.0f + d.local.x * 0.01f);
        r.setBlend(Renderer2D::Blend::Additive);
        using Color = Renderer2D::Color;
        Color base{lv.glow[0], lv.glow[1], lv.glow[2], 0.22f + 0.10f * pulse}, top{lv.glow[0], lv.glow[1], lv.glow[2], 0.0f};
        float w = std::max(1.5f, 1.5f * px);
        Vec2 a0 = at + side * w, a1 = at - side * w, tip = at + up * 900.0f;
        r.triangleV(a0, base, a1, base, tip, top);
        r.fill(lv.glow[0], lv.glow[1], lv.glow[2], 0.07f + 0.06f * pulse);
        r.circle(at.x + up.x * 6.0f, at.y + up.y * 6.0f, 16.0f + 4.0f * pulse, 20);
        r.setBlend(Renderer2D::Blend::Normal);
        // The capsule: a rounded box standing on end, the trim round its middle.
        Vec2 c = at + up * 7.0f;
        r.fill(0.92f, 0.93f, 0.95f, 1.0f);
        r.circle(c.x + up.x * 3.5f, c.y + up.y * 3.5f, 4.5f, 12);
        r.circle(c.x - up.x * 3.5f, c.y - up.y * 3.5f, 4.5f, 12);
        Vec2 q0 = c + side * 4.5f + up * 3.5f, q1 = c - side * 4.5f + up * 3.5f, q2 = c - side * 4.5f - up * 3.5f, q3 = c + side * 4.5f - up * 3.5f;
        r.quad(q0.x, q0.y, q1.x, q1.y, q2.x, q2.y, q3.x, q3.y);
        r.fill(lv.dye[0], lv.dye[1], lv.dye[2], 1.0f);
        Vec2 b0 = c + side * 4.6f + up * 1.2f, b1 = c - side * 4.6f + up * 1.2f, b2 = c - side * 4.6f - up * 1.2f, b3 = c + side * 4.6f - up * 1.2f;
        r.quad(b0.x, b0.y, b1.x, b1.y, b2.x, b2.y, b3.x, b3.y);
        r.setBlend(Renderer2D::Blend::Additive);
        r.fill(lv.hot[0], lv.hot[1], lv.hot[2], 0.6f + 0.4f * pulse);
        r.circle(c.x + up.x * 5.0f, c.y + up.y * 5.0f, 1.6f, 8);
        r.setBlend(Renderer2D::Blend::Normal);
    }
}

// ---- The ship blows up -----------------------------------------------------------
// Too fast onto the ground (or the water), and the ship goes up: a flash that
// lights the land round it, a fireball in the exhaust's own fire and smoke,
// burning pieces and bits of hull thrown out, the view shaken. What is left
// is a scorch mark and a few black pieces, smouldering. R calls the rescue as
// before. The other players see it go up too.
struct Boom {
    int planet = -1;
    Vec2 local;            // from the world's center
    float t = 0.0f;        // seconds since
    float size = 1.0f;     // 1 = at the landing limit; more, the faster it came down
    bool mine = false;     // (only mine feeds the exhaust's grid: it is round my ship)
};
static std::vector<Boom> gBooms;
static constexpr float BOOM_TIME = 3.0f;      // flash, fire and shake are over by then

static void startBoom(const Planet& p, Vec2 world, float size, bool mine, const Livery& lv) {
    int planet = (int)(&p - &app.planets[0]);
    if (gBooms.size() >= 4) gBooms.erase(gBooms.begin());
    Boom b;
    b.planet = planet;
    b.local = world - p.center;
    b.size = size;
    b.mine = mine;
    gBooms.push_back(b);
    if (planet != app.dominantIdx) return;
    Vec2 up = b.local.normalize(), side(-up.y, up.x);
    auto dirUp = [&](float spread) {           // a way out from the ground: up, give or take `spread` degrees
        float a = (fxRand() - 0.5f) * 2.0f * spread;
        return up * cosd(a) + side * sind(a);
    };
    for (int i = 0; i < 46; i++) {             // burning bits
        const float hot[3] = {1.0f, 0.55f + 0.35f * fxRand(), 0.15f + 0.2f * fxRand()};
        spawnParticle(world + up * 6.0f, dirUp(95.0f) * ((2.0f + 6.0f * fxRand()) * size), 0.6f + 1.0f * fxRand(),
                      1.6f + 2.2f * fxRand(), hot, 2);
    }
    for (int i = 0; i < 20; i++) {             // the hull, in pieces
        const float* c = i % 3 == 0 ? lv.crown : lv.wing;
        const float col[3] = {c[0] * 0.8f, c[1] * 0.8f, c[2] * 0.8f};
        spawnParticle(world + up * 6.0f, dirUp(80.0f) * ((1.8f + 4.5f * fxRand()) * size), 1.4f + 1.2f * fxRand(),
                      1.5f + 1.8f * fxRand(), col, 7);
    }
    for (int i = 0; i < 26; i++) {             // smoke
        const float col[3] = {0.16f, 0.15f, 0.15f};
        spawnParticle(world + up * (4.0f + 20.0f * fxRand()), dirUp(120.0f) * (0.3f + 1.4f * fxRand()),
                      2.5f + 2.5f * fxRand(), 9.0f + 9.0f * fxRand(), col, 3);
    }
}
static void blowUp(const Planet& p, float speed) {
    gShipBlown = true;
    float size = std::clamp(speed / std::max(gDebug.blowSpeed, 0.5f), 1.0f, 2.2f);
    startBoom(p, app.lander.pos, size, true, app.lander.livery);
}
// The exhaust's grid takes the fireball (updatePlume calls it each frame):
// a ring of fire thrown out and up for the first part of a second.
static bool boomFeedsPlume() {
    for (const Boom& b : gBooms) if (b.mine && b.t < 1.2f) return true;
    return false;
}
static void boomPlume(Plume& pl, float timeScale) {
    for (const Boom& b : gBooms) {
        if (!b.mine || b.t > 0.35f || b.planet != app.dominantIdx) continue;
        Vec2 up = b.local.normalize(), side(-up.y, up.x);
        Vec2 at = pl.openAbove(b.local + up * 4.0f, up, Plume::CELL * 4.0f);
        for (int k = 0; k < 10; k++) {
            float a = -85.0f + 170.0f * (k + fxRand()) / 10.0f;
            Vec2 dir = up * cosd(a) + side * sind(a);
            float sp = (1.6f + 1.4f * fxRand()) * b.size;
            pl.inject(at, at + dir * (Plume::CELL * 3.0f), dir * sp, 16.0f * b.size, 2.6f * timeScale, 0.9f * timeScale, 0.9f);
        }
    }
}
// Each frame: the clocks, the shake, and the smoulder over my wreck.
static void updateBooms(float dt) {
    for (size_t i = 0; i < gBooms.size();) {
        gBooms[i].t += dt;
        if (gBooms[i].t > BOOM_TIME && !(gBooms[i].mine && gShipBlown)) gBooms.erase(gBooms.begin() + i);
        else i++;
    }
    if (gShipBlown && app.state == CRASHED && app.stuckIdx == app.dominantIdx && fxRand() < 6.0f * dt) {
        const Planet& p = dominantPlanet();
        Vec2 up = (app.lander.pos - p.center).normalize();
        const float col[3] = {0.2f, 0.19f, 0.19f};
        spawnParticle(app.lander.pos + up * 4.0f + Vec2(up.y, -up.x) * ((fxRand() - 0.5f) * 30.0f),
                      up * (0.4f + 0.4f * fxRand()), 3.0f + 2.0f * fxRand(), 6.0f + 6.0f * fxRand(), col, 3);
    }
}
// How hard the view shakes now, in pixels.
static float boomShake() {
    float s = 0.0f;
    for (const Boom& b : gBooms) {
        if (b.planet != app.dominantIdx || b.t > 0.9f) continue;
        Vec2 at = app.planets[b.planet].center + b.local;
        float near = 1.0f - std::min(1.0f, (at - playerPos()).length() / 1500.0f);
        float k = 1.0f - b.t / 0.9f;
        s = std::max(s, 14.0f * b.size * k * k * near);
    }
    return s;
}
// What is left: a scorch on the ground and a few black pieces, at `world`
// (where the ship stood). Inside an active world-space batch.
static void drawWreck(Renderer2D& r, const Planet& p, Vec2 world, const Livery& lv) {
    // On the ground where the ship's shadow lay (drawBlobShadow: below the
    // silhouette line, the ground seen from a little above).
    float ang = atan2d(world.y - p.center.y, world.x - p.center.x);
    Vec2 up(cosd(ang), sind(ang)), side(-up.y, up.x);
    const float RX = 50.0f, RY = RX * 0.64f;
    Vec2 foot = p.center + up * (p.visibleRadius(ang) - 30.0f * 0.64f);
    unsigned int h = (unsigned int)(int)(world.x * 7.0f) * 2654435761u ^ (unsigned int)(int)(world.y * 3.0f);
    auto rnd = [&h]() { h = h * 1664525u + 1013904223u; return (h >> 8) * (1.0f / 16777216.0f); };
    // The scorch: a dark core fading out to its rim.
    using Color = Renderer2D::Color;
    Color dark{0.04f, 0.035f, 0.03f, 0.62f}, clear{0.04f, 0.035f, 0.03f, 0.0f};
    const int SEG = 24;
    for (int i = 0; i < SEG; i++) {
        float a0 = (float)i / SEG * 6.2831853f, a1 = (float)(i + 1) / SEG * 6.2831853f;
        Vec2 i0 = foot + side * (cosf(a0) * RX * 0.5f) + up * (sinf(a0) * RY * 0.5f);
        Vec2 i1 = foot + side * (cosf(a1) * RX * 0.5f) + up * (sinf(a1) * RY * 0.5f);
        Vec2 o0 = foot + side * (cosf(a0) * RX) + up * (sinf(a0) * RY);
        Vec2 o1 = foot + side * (cosf(a1) * RX) + up * (sinf(a1) * RY);
        r.triangleV(foot, dark, i0, dark, i1, dark);
        r.triangleV(i0, dark, o0, clear, o1, clear);
        r.triangleV(i0, dark, o1, clear, i1, dark);
    }
    // The pieces: bent plates, charred, lying about in it.
    for (int i = 0; i < 7; i++) {
        float x = (rnd() - 0.5f) * 1.5f * RX, y = (rnd() - 0.5f) * RY;
        float s = 4.0f + 6.0f * rnd(), tilt = (rnd() - 0.5f) * 100.0f;
        Vec2 c = foot + side * x + up * (y + s * 0.3f);
        Vec2 d0 = side * cosd(tilt) + up * sind(tilt), d1(-d0.y, d0.x);
        float k = 0.35f + 0.3f * rnd();
        r.fill(lv.wing[0] * k, lv.wing[1] * k, lv.wing[2] * k, 1.0f);
        Vec2 p0 = c + d0 * s + d1 * (s * 0.3f), p1 = c - d0 * (s * 0.7f) + d1 * (s * 0.5f), p2 = c - d0 * s - d1 * (s * 0.2f);
        r.triangle(p0.x, p0.y, p1.x, p1.y, p2.x, p2.y);
    }
}
// The flash and the ring of the blast, over the dark (they are light).
// Inside an active world-space batch.
static void drawBoomFx(Renderer2D& r) {
    const Planet& p = dominantPlanet();
    r.setBlend(Renderer2D::Blend::Additive);
    for (const Boom& b : gBooms) {
        if (b.planet != app.dominantIdx || b.t > 1.2f) continue;
        Vec2 at = p.center + b.local + b.local.normalize() * 10.0f;
        float k = 1.0f - b.t / 1.2f;
        float flash = b.t < 0.12f ? 1.0f : std::max(0.0f, 1.0f - (b.t - 0.12f) / 0.5f);
        r.fill(1.0f, 0.78f, 0.45f, 0.40f * flash);
        r.circle(at.x, at.y, (30.0f + 80.0f * std::min(1.0f, b.t / 0.25f)) * b.size, 28);
        r.fill(1.0f, 0.95f, 0.80f, 0.75f * flash);
        r.circle(at.x, at.y, (14.0f + 26.0f * std::min(1.0f, b.t / 0.2f)) * b.size, 20);
        // The ring: out along the ground and up, thinning.
        float ring = (30.0f + 420.0f * sqrtf(b.t / 1.2f)) * b.size, px = 1.0f / std::max(app.view.scale, 1e-4f);
        r.fill(1.0f, 0.8f, 0.6f, 0.35f * k * k);
        const int SEG = 40;
        Vec2 prev = at + Vec2(ring, 0.0f);
        for (int i = 1; i <= SEG; i++) {
            float a = (float)i / SEG * 6.2831853f;
            Vec2 next = at + Vec2(cosf(a), sinf(a)) * ring;
            r.line(prev.x, prev.y, next.x, next.y, std::max(2.0f * px, 5.0f * k));
            prev = next;
        }
    }
    r.setBlend(Renderer2D::Blend::Normal);
}

// ---- Grown again from your genetic code -------------------------------------------
// When you die, the ship makes you again beside it: a strand of light from
// the hull to the ground, a double helix spinning up out of it as tall as
// you, a glow filling out round it, a flash, and you are standing there with
// a full suit. Nothing answers the keys meanwhile (a couple of seconds).
static constexpr float REGROW_TIME = 2.6f;
static float gRegrowT = -1.0f;      // seconds into it (-1 = not)
static Vec2 gRegrowLocal;           // where you will stand, from the world's center
static int gRegrowPlanet = -1;

static void startRegrow() {
    if (app.state != LANDED) return;
    const Planet& p = app.planets[app.stuckIdx];
    float ang = atan2d(app.lander.pos.y - p.center.y, app.lander.pos.x - p.center.x);
    ang += 38.0f / (p.baseRadius * DEG2RAD);
    float surfR = p.visibleRadius(ang);
    gRegrowLocal = Vec2(cosd(ang), sind(ang)) * (surfR + Astronaut::RADIUS + 2.0f);
    gRegrowPlanet = app.stuckIdx;
    gRegrowT = 0.0f;
    app.spacewalking = false;
    app.astronaut.active = false;
}
static void updateRegrow(float dt) {
    static bool shown = false;
    if (gRegrowT < 0.0f) {
        if (shown) { shown = false; EM_ASM({ if (window.setRegrow) window.setRegrow(-1); }); }
        return;
    }
    if (app.state != LANDED || gRegrowPlanet != app.stuckIdx) { gRegrowT = -1.0f; return; }
    gRegrowT += dt;
    // (The page's loading bar, as the user asked on the board: "Maybe it
    // shows an animation of a double helix and a loading bar type thing.")
    shown = true;
    EM_ASM({ if (window.setRegrow) window.setRegrow($0); }, std::min(1.0f, gRegrowT / REGROW_TIME));
    if (gRegrowT < REGROW_TIME) return;
    gRegrowT = -1.0f;
    const Planet& p = app.planets[gRegrowPlanet];
    Vec2 at = p.center + gRegrowLocal;
    app.astronaut.spawn(at);
    app.spacewalking = true;
    app.suit = 1.0f;
    app.hits = maxHits();
    app.airOut = 0.0f;
    const float col[3] = {app.astronaut.livery.hot[0], app.astronaut.livery.hot[1], app.astronaut.livery.hot[2]};
    for (int i = 0; i < 24; i++) {
        float a = fxRand() * 360.0f, sp = 1.0f + 3.0f * fxRand();
        spawnParticle(at, Vec2(cosd(a), sind(a)) * sp, 0.3f + 0.4f * fxRand(), 1.0f + fxRand(), col, 0);
    }
}
static bool regrowing() { return gRegrowT >= 0.0f; }
// Over the dark (it is light), inside an active world-space batch.
static void drawRegrow(Renderer2D& r, float time) {
    if (gRegrowT < 0.0f || gRegrowPlanet != app.dominantIdx) return;
    const Planet& p = dominantPlanet();
    const Livery& lv = app.astronaut.livery;
    Vec2 up = gRegrowLocal.normalize(), side(-up.y, up.x);
    // (Where the figure will be drawn: on the walking line, below its body.)
    Vec2 feet = p.center + gRegrowLocal - up * (Astronaut::RADIUS + NearField::WALK_DROP);
    Vec2 stand = feet + up * 20.0f;
    float k = gRegrowT / REGROW_TIME;
    float in = std::min(1.0f, gRegrowT / 0.4f);
    float px = 1.0f / std::max(app.view.scale, 1e-4f);
    r.setBlend(Renderer2D::Blend::Additive);
    // The strand from the hull.
    Vec2 hull = app.lander.pos + up * 4.0f;
    r.fill(lv.glow[0], lv.glow[1], lv.glow[2], 0.45f * in * (1.0f - 0.5f * k));
    r.line(hull.x, hull.y, feet.x + up.x * 4.0f, feet.y + up.y * 4.0f, std::max(1.5f * px, 2.0f));
    // The helix, climbing as it goes.
    float tall = 44.0f * std::min(1.0f, k / 0.7f);
    const int N = 24;
    for (int j = 0; j < N; j++) {
        float y = tall * j / (N - 1);
        float ph = j * 0.62f + time * 7.0f;
        float w = 10.0f * (0.6f + 0.4f * sinf(j * 0.3f + 1.0f));
        Vec2 a = feet + up * y + side * (sinf(ph) * w), b = feet + up * y - side * (sinf(ph) * w);
        float front = 0.5f + 0.5f * cosf(ph);
        r.fill(lv.bright[0], lv.bright[1], lv.bright[2], (0.35f + 0.55f * front) * in);
        r.circle(a.x, a.y, 1.9f + 0.9f * front, 8);
        r.fill(lv.glow[0], lv.glow[1], lv.glow[2], (0.35f + 0.55f * (1.0f - front)) * in);
        r.circle(b.x, b.y, 1.9f + 0.9f * (1.0f - front), 8);
        if (j % 2 == 0) {
            r.fill(lv.hot[0], lv.hot[1], lv.hot[2], 0.25f * in);
            r.line(a.x, a.y, b.x, b.y, std::max(1.0f * px, 0.8f));
        }
    }
    // The body filling out round it, and the flash at the end.
    float fill = smoothstepf(0.35f, 0.95f, k);
    r.fill(lv.glow[0], lv.glow[1], lv.glow[2], 0.28f * fill);
    r.ellipse(stand.x, stand.y, 12.0f * fill + 2.0f, 22.0f * fill + 2.0f, 20);
    float flash = smoothstepf(0.88f, 1.0f, k);
    r.fill(lv.hot[0], lv.hot[1], lv.hot[2], 0.55f * flash);
    r.circle(stand.x, stand.y, 8.0f + 22.0f * flash, 20);
    r.setBlend(Renderer2D::Blend::Normal);
}

// Lose the pack, the hold and the cows in it. (Your kit is kept.)
static void loseCargo() {
    for (int i = 0; i < Items::MATERIALS; i++) app.pack[i] = app.hold[i] = 0;
    app.cargo = 0;
    app.inventoryDirty = true;
}

static void onCrashed() {
    closeTrade();
    app.warp = 1;
    // What was aboard stays by the wreck (not in the star: that is the end of it).
    bool left = false;
    if (app.stuckIdx >= 0 && !app.planets[app.stuckIdx].isSun) {
        const Planet& p = app.planets[app.stuckIdx];
        Vec2 up = (app.lander.pos - p.center).normalize(), side(-up.y, up.x);
        left = leaveLost(app.stuckIdx, restingPoint(p, app.lander.pos + side * 46.0f + up * 20.0f), app.pack, app.hold);
    }
    loseCargo();
    EM_ASM({ window.WRECK_BLOWN = $0; window.WRECK_LEFT = $1; }, gShipBlown ? 1 : 0, left ? 1 : 0);
    saveGame();          // saved where the rescue will set you down: no reloading out of it
}

// The fetched ship is down: dust off the ground under it, the word, and the
// open panel sees the hold.
static void fetchLanded(const Planet& p) {
    Vec2 up = app.lander.landingOffset.normalize(), side(-up.y, up.x);
    Vec2 feet = app.lander.pos - up * (app.lander.radius * 0.9f);
    float g[3];
    p.groundTone(feet - up * 6.0f, g);
    const float col[3] = {g[0] * 0.85f, g[1] * 0.85f, g[2] * 0.85f};
    for (int i = 0; i < 16; i++) {
        float s = i % 2 ? 1.0f : -1.0f;
        Vec2 v = side * (s * (0.8f + 1.8f * fxRand())) + up * (0.3f + 0.7f * fxRand());
        spawnParticle(feet + side * (s * app.lander.radius * (0.3f + 0.6f * fxRand())), v, 0.5f + 0.4f * fxRand(),
                      0.9f + 1.0f * fxRand(), col, 7);
    }
    notice("Your ship is down on the paving");
    saveGame();
    if (app.tradePost >= 0) pushTrade();
}

// ============================================================================
// The ship comes down broken. (The user, 2026-12-07: "Let's change the
// tutorial so your ship is broken... you drop in on the planet and it shows
// you how to harvest carbon, then you go sell it, and then they tell you how
// to dig and you go get some ferrite, and then they gift you the sword and you
// go use it in the cave to get calcite. They then use the calcite to fix your
// ship.") A new game opens on the ship falling out of the sky trailing fire
// and smoke, a few hundred units from a trading post, and coming down hard
// beside it (CRASH_FAR). It will not lift off. It smokes and throws sparks
// until the post's people mend it, at the trader's Equipment tab, in two
// goes: the hull from ferrite (and the trader gives you the blade with it),
// then the engine from calcite (and they fill the tank). The task line walks
// you there (objective). app.broken says how far that has got.
// ============================================================================
static constexpr float CRASH_TIME = 3.0f;       // seconds from the top of the fall to the ground
static constexpr float CRASH_HIGH = 1500.0f;    // how far up it starts...
static constexpr float CRASH_WIDE = 650.0f;     // ...and how far off to one side
static constexpr float MEND_GLOW = 3.5f;        // seconds the locals' light stands on the ship as they mend it
static float gCrashSide = 1.0f;                 // which way along the ground it comes in from
static float gCrashShakeT = -1.0f;              // seconds since it hit (-1 = none to shake for)
static float gMendGlow = 0.0f;                  // seconds left of the light on the ship
static bool hasBlade() { return app.broken < 2; }
static bool crashing() { return gCrashT >= 0.0f; }

// Where the falling ship is, `s` of the way back up its path (1 = the top,
// 0 = on the ground), from where it will rest (landingOffset): a slant
// down, steepening, that is still going fast when it hits.
static void crashPose(const Planet& body, float s) {
    Lander& l = app.lander;
    Vec2 up = l.landingOffset.normalize(), side(-up.y, up.x);
    float h = CRASH_HIGH * (0.55f * s + 0.45f * s * s);
    float w = CRASH_WIDE * s * gCrashSide;
    l.pos = body.center + l.landingOffset + up * h + side * w;
    // Leaning into the fall, and rocking as it goes.
    float t = (1.0f - s) * CRASH_TIME;
    float upright = atan2d(up.y, up.x) + 90.0f;
    l.rotation = l.targetRotation = upright - gCrashSide * (22.0f + 9.0f * sinf(t * 7.0f) + 5.0f * sinf(t * 17.0f));
}
static void beginCrash(float angle) {
    parkShip(app.homeIdx, angle, app.lander.fuel);
    gCrashT = 0.0f;
    gCrashShakeT = -1.0f;
    gCrashSide = emscripten_random() < 0.5f ? -1.0f : 1.0f;
    const Planet& p = homePlanet();
    crashPose(p, 1.0f);
    // Framed for the height it falls from, as a drop-in is (startRun).
    app.view.focusX = app.lander.pos.x;
    app.view.focusY = app.lander.pos.y;
    app.camAlt = CRASH_HIGH;
    app.view.scale = std::fmin(gDebug.cameraGroundZoom, app.height * gDebug.cameraFraming / CRASH_HIGH);
}
// It hits: earth thrown up, smoke and burning bits, sparks, the view shaken.
// The legs take it, it slides a little and rocks upright (Lander::settle).
static void crashImpact(const Planet& body) {
    Lander& l = app.lander;
    Vec2 up = l.landingOffset.normalize(), side(-up.y, up.x);
    l.pos = body.center + l.landingOffset;
    l.rotation = l.targetRotation = atan2d(up.y, up.x) + 90.0f - gCrashSide * 18.0f;
    l.vel = body.orbitVel - up * 6.0f - side * (2.5f * gCrashSide);
    l.land(body);
    l.vel = body.orbitVel;
    gCrashShakeT = 0.0f;
    Vec2 feet = l.pos - up * (l.radius * 0.9f);
    float g[3];
    body.groundTone(feet - up * 6.0f, g);
    const float earth[3] = {g[0] * 0.85f, g[1] * 0.85f, g[2] * 0.85f};
    auto spray = [&](float spread, float lo, float hi) {    // out of the ground: up, give or take `spread` degrees
        float a = (fxRand() - 0.5f) * 2.0f * spread;
        return (up * cosd(a) + side * sind(a)) * (lo + (hi - lo) * fxRand());
    };
    for (int i = 0; i < 30; i++)
        spawnParticle(feet + side * ((fxRand() - 0.5f) * l.radius * 1.6f), spray(80.0f, 1.0f, 4.5f), 0.7f + 0.6f * fxRand(),
                      1.0f + 1.6f * fxRand(), earth, 7);
    for (int i = 0; i < 18; i++) {
        const float smoke[3] = {0.18f, 0.17f, 0.17f};
        spawnParticle(feet + up * (6.0f + 14.0f * fxRand()), spray(110.0f, 0.3f, 1.4f), 2.5f + 2.5f * fxRand(),
                      8.0f + 8.0f * fxRand(), smoke, 3);
    }
    for (int i = 0; i < 22; i++) {
        const float hot[3] = {1.0f, 0.55f + 0.35f * fxRand(), 0.15f + 0.2f * fxRand()};
        spawnParticle(l.pos, spray(100.0f, 1.0f, 4.0f), 0.5f + 0.8f * fxRand(), 1.2f + 1.6f * fxRand(), hot, 2);
    }
    showEvent("Crash landing", "Your ship came down hard by a trading post. It won't fly again until it is mended.");
    saveGame();
}
// Each LANDED frame while it falls (after Lander::settle has put it where it
// will rest): where it is now, and the fire and smoke it trails.
static void updateCrash(const Planet& body, float timeScale) {
    gCrashT += timeScale / 60.0f;
    if (gCrashT >= CRASH_TIME) {
        gCrashT = -1.0f;
        crashImpact(body);
        return;
    }
    float s = 1.0f - gCrashT / CRASH_TIME;
    crashPose(body, s);
    Lander& l = app.lander;
    Vec2 nose(cosd(l.rotation - 90.0f), sind(l.rotation - 90.0f));     // (the way the hull points)
    Vec2 tail = l.pos - nose * (l.radius * 0.8f);
    Vec2 up = l.landingOffset.normalize(), side(-up.y, up.x);
    // (Back up the path it came down: particles move over the world's ground.)
    Vec2 back = (up * (CRASH_HIGH * (0.55f + 0.9f * s)) + side * (CRASH_WIDE * gCrashSide)).normalize();
    static float owed = 0.0f;
    owed += timeScale * 0.9f;
    for (; owed >= 1.0f; owed -= 1.0f) {
        const float hot[3] = {1.0f, 0.5f + 0.4f * fxRand(), 0.12f + 0.2f * fxRand()};
        Vec2 jig = side * ((fxRand() - 0.5f) * 8.0f);
        spawnParticle(tail + jig, back * (1.0f + 2.0f * fxRand()), 0.3f + 0.4f * fxRand(), 1.4f + 1.8f * fxRand(), hot, 2);
        if (fxRand() < 0.55f) {
            const float smoke[3] = {0.20f, 0.19f, 0.19f};
            spawnParticle(tail + jig, back * (0.4f + 0.8f * fxRand()), 1.6f + 1.6f * fxRand(), 6.0f + 6.0f * fxRand(), smoke, 3);
        }
    }
}
// How hard the view shakes for it now, in pixels.
static float crashShake() {
    if (gCrashShakeT < 0.0f || gCrashShakeT > 0.8f) return 0.0f;
    float k = 1.0f - gCrashShakeT / 0.8f;
    return 16.0f * k * k;
}

// A broken ship smokes (dark from the split hull and the engine, lighter
// once only the engine is left) and now and then throws a few sparks, while
// you are anywhere near it.
static void updateBrokenShip(float dt) {
    if (gCrashShakeT >= 0.0f) gCrashShakeT = gCrashShakeT > 2.0f ? -1.0f : gCrashShakeT + dt;
    gMendGlow = std::max(0.0f, gMendGlow - dt);
    if (app.broken <= 0 || app.state != LANDED || crashing() || app.stuckIdx != app.dominantIdx || app.fetchT > 0.0f) return;
    if ((app.lander.pos - playerPos()).length() > 2500.0f) return;
    const Lander& l = app.lander;
    Vec2 up = l.landingOffset.normalize(), side(-up.y, up.x);
    Vec2 crack = l.pos + side * (l.radius * 0.35f) + up * (l.radius * 0.25f), engine = l.pos - up * (l.radius * 0.55f);
    static float owed = 0.0f, sparkIn = 1.0f;
    owed += dt * (app.broken >= 2 ? 7.0f : 3.0f);
    for (; owed >= 1.0f; owed -= 1.0f) {
        bool hull = app.broken >= 2 && fxRand() < 0.6f;
        float shade = hull ? 0.16f : app.broken >= 2 ? 0.22f : 0.42f;
        const float col[3] = {shade, shade * 0.97f, shade * 0.95f};
        Vec2 from = (hull ? crack : engine) + side * ((fxRand() - 0.5f) * 6.0f);
        spawnParticle(from, up * (0.35f + 0.45f * fxRand()) + side * ((fxRand() - 0.5f) * 0.3f), 2.6f + 2.0f * fxRand(),
                      5.0f + 5.0f * fxRand(), col, 3);
    }
    sparkIn -= dt;
    if (sparkIn <= 0.0f) {
        sparkIn = app.broken >= 2 ? 0.7f + 2.0f * fxRand() : 2.5f + 3.5f * fxRand();
        Vec2 from = app.broken >= 2 && fxRand() < 0.5f ? crack : engine;
        int n = 4 + (int)(4.0f * fxRand());
        for (int i = 0; i < n; i++) {
            const float hot[3] = {1.0f, 0.75f + 0.2f * fxRand(), 0.35f + 0.3f * fxRand()};
            float a = (fxRand() - 0.5f) * 160.0f;
            Vec2 v = (up * cosd(a) + side * sind(a)) * (1.0f + 2.2f * fxRand());
            spawnParticle(from, v, 0.25f + 0.35f * fxRand(), 0.8f + 0.8f * fxRand(), hot, 0);
        }
    }
}
// W aboard a broken ship: the engine coughs, and the line says why.
static void engineDead() {
    const Lander& l = app.lander;
    const Planet& p = app.planets[app.stuckIdx];
    Vec2 up = (l.pos - p.center).normalize(), side(-up.y, up.x);
    Vec2 engine = l.pos - up * (l.radius * 0.7f);
    for (int i = 0; i < 10; i++) {
        const float smoke[3] = {0.24f, 0.23f, 0.23f};
        spawnParticle(engine + side * ((fxRand() - 0.5f) * 10.0f), (side * (fxRand() - 0.5f) * 1.6f) - up * (0.2f * fxRand()),
                      1.4f + 1.2f * fxRand(), 4.0f + 4.0f * fxRand(), smoke, 3);
    }
    for (int i = 0; i < 6; i++) {
        const float hot[3] = {1.0f, 0.7f, 0.3f};
        float a = (fxRand() - 0.5f) * 140.0f;
        spawnParticle(engine, (up * -cosd(a) + side * sind(a)) * (1.0f + 1.5f * fxRand()), 0.25f + 0.3f * fxRand(), 1.0f, hot, 0);
    }
    notice(app.broken >= 2 ? "It won't lift off: the hull is split and the engine is dead. The trader at the post can mend it"
                           : "The engine is still dead: the trader mends it with calcite");
}
// The trader's Equipment tab, while the ship is broken: the mending as a
// tile of its own (REPAIR_TILE), for the page's grid, as pushTrade writes
// an upgrade: two levels, hull then engine, free but for the material.
static std::string repairTile(bool hold) {
    if (app.broken <= 0) return std::string();
    int item = app.broken >= 2 ? Trade::FERRITE : Trade::CALCITE;
    int need = app.broken >= 2 ? MEND_FERRITE : MEND_CALCITE;
    int have = haveItem(item, hold);
    return "{\"id\":" + std::to_string(REPAIR_TILE) + ",\"lvl\":" + std::to_string(2 - app.broken) +
           ",\"max\":2,\"cr\":0,\"can\":" + std::to_string(have >= need ? 1 : 0) + ",\"now\":0,\"next\":0,\"mats\":[{\"id\":" +
           std::to_string(item) + ",\"need\":" + std::to_string(need) + ",\"have\":" + std::to_string(have) +
           ",\"known\":" + std::to_string((app.everHeld >> item) & 1u) + "}]}";
}
// What the trader says about it (the page words it: shell.html mendLine):
// 0 nothing (it flies, and they have not just mended it), 1 sell me something
// first, 2 the hull wants ferrite, 3 you have the ferrite, 7 the hull mended
// just now (and the blade given), 4 the engine wants calcite, 5 you have the
// calcite, 6 the engine mended just now.
static int mendTalk(bool hold) {
    bool justNow = gMendedAt >= 0 && gMendedAt == app.tradePost;
    if (app.broken <= 0) return justNow ? 6 : 0;
    if (!(app.flags & App::F_SOLD)) return 1;
    if (app.broken >= 2) return haveItem(Trade::FERRITE, hold) >= MEND_FERRITE ? 3 : 2;
    if (justNow) return 7;
    return haveItem(Trade::CALCITE, hold) >= MEND_CALCITE ? 5 : 4;
}
// The page's Mend button: the post's people mend the next part of the ship
// with what you brought. Returns 1 if they did.
static int mendShip() {
    if (app.broken <= 0 || app.tradePost < 0) return 0;
    const Planet& p = dominantPlanet();
    if (app.tradePost >= (int)p.outposts.size()) return 0;
    bool hold = holdAtPost(app.tradePost);
    int item = app.broken >= 2 ? Trade::FERRITE : Trade::CALCITE;
    int need = app.broken >= 2 ? MEND_FERRITE : MEND_CALCITE;
    if (haveItem(item, hold) < need) return 0;
    takeItem(item, need, hold);
    const std::string keeper = p.outposts[app.tradePost].keeper;
    app.broken--;
    gMendGlow = MEND_GLOW;
    gMendedAt = app.tradePost;
    const bool pad = Input::sticksUsed();
    if (app.broken == 1) {
        // The blade is yours now (hasBlade), and the trader holds it out:
        // taking it (or shutting the panel) shows it (beginGift).
        gGiftPending = true;
    } else {
        app.flags |= App::F_MENDED;
        app.lander.fuel = maxFuel();
        showEvent("Your ship is mended", keeper + "'s people mended the engine and filled your tank. " +
                                             (pad ? "Board it and push the stick up to lift off." : "Board it and hold W to lift off."));
    }
    // A few motes of the locals' colour on the ship, in their light.
    if (app.state == LANDED && app.stuckIdx == app.dominantIdx) {
        const float* c = p.folk.accent;
        Vec2 up = (app.lander.pos - p.center).normalize();
        for (int i = 0; i < 18; i++) {
            float a = fxRand() * 360.0f, sp = 0.4f + 1.2f * fxRand();
            spawnParticle(app.lander.pos + up * ((fxRand() - 0.3f) * 30.0f), Vec2(cosd(a), sind(a)) * sp + up * 0.4f,
                          0.9f + 0.8f * fxRand(), 1.6f + 1.4f * fxRand(), c, 0);
        }
    }
    dealDone(12);
    return 1;
}

// ============================================================================
// The blade, given. (The user, 2026-12-07: "When it give you the blade I
// want it to be like breath of the wild style where it's really clear you get
// the item.") Taken from the trader (or the panel shut), the moment is held:
// the figure lifts the lit blade straight up over its head, the camera comes
// in on it, sparks of light come off it, and the page dims the rest of the
// screen with the blade drawn large in a burst of light and its name and what
// it does in a box below (window.itemGet). Nothing else moves you meanwhile.
// After GIFT_MIN seconds, E, a click or a tap goes on.
// ============================================================================
static constexpr float GIFT_MIN = 1.4f;
static constexpr float GIFT_ZOOM = 1.7f;        // the camera, that much closer
static bool gGiftKey = false;                   // E, last frame (it must be let go and pressed again)
static bool gifting() { return gGiftT >= 0.0f; }
static void beginGift() {
    gGiftPending = false;
    if (!app.spacewalking) return;
    gGiftT = 0.0f;
    gGiftKey = true;
    app.swordT = -1.0f;
    const bool pad = Input::sticksUsed();
    const Planet& p = dominantPlanet();
    std::string from = app.nearPost >= 0 && app.nearPost < (int)p.outposts.size() ? p.outposts[app.nearPost].keeper : std::string();
    EM_ASM({ if (window.itemGet) window.itemGet(UTF8ToString($0), UTF8ToString($1), UTF8ToString($2), UTF8ToString($3), $4); },
           "Blade", from.c_str(),
           "A blade of light. It lights your way in the dark, and cuts whatever comes for you: crawlers at night, bats in the caves.",
           pad ? "Tap the blade on the bar to draw it" : "Press 2 to draw it, and click to cut", (double)app.astronaut.livery.hue);
}
static void endGift() {
    if (!gifting()) return;
    gGiftT = -1.0f;
    app.prevExitKey = true;              // (the E that closed it does not go on to the stall)
    app.idleFor = 0.0f;
    EM_ASM({ if (window.itemGetDone) window.itemGetDone(); });
}
// The page: a click or a tap on the showing.
extern "C" EMSCRIPTEN_KEEPALIVE void giftDone() {
    if (gGiftT >= GIFT_MIN) endGift();
}
static void updateGift(float dt) {
    if (!gifting()) return;
    if (!app.spacewalking) { endGift(); return; }
    gGiftT += dt;
    bool k = Input::isKeyDown(Input::KEY_E);
    if (k && !gGiftKey && gGiftT >= GIFT_MIN) { endGift(); return; }
    gGiftKey = k;
    // Light coming off the raised blade.
    const Astronaut& a = app.astronaut;
    const Planet& p = dominantPlanet();
    Vec2 up = (a.pos - p.center).normalize(), side(-up.y, up.x);
    Vec2 tip = a.pos + up * (Astronaut::BODY_UP + 34.0f);
    static const float glow[3] = {0.80f, 1.0f, 0.95f};
    float rate = gGiftT < 0.6f ? 40.0f : 14.0f;
    for (float n = rate * dt + fxRand(); n >= 1.0f; n -= 1.0f) {
        float along = (fxRand() - 0.3f) * 28.0f, out = (fxRand() - 0.5f) * 2.0f;
        spawnParticle(tip - up * along + side * (out * 4.0f), side * (out * 0.5f) + up * (0.15f + 0.35f * fxRand()),
                      0.6f + 0.6f * fxRand(), 1.0f + 1.2f * fxRand(), glow, 0);
    }
}

// The light the locals lower a fetched ship in: a shaft of their colour from
// high above, down to the hull, fading as it nears the ground. (The same
// light stands on the ship while they mend it.) Inside an active world-space
// batch.
static void drawFetchBeam(Renderer2D& r) {
    if ((app.fetchT <= 0.0f && gMendGlow <= 0.0f) || app.state != LANDED) return;
    using Color = Renderer2D::Color;
    const Planet& p = app.planets[app.stuckIdx];
    const float* c = p.folk.accent;
    Vec2 at = app.lander.pos, up = (at - p.center).normalize(), side(-up.y, up.x);
    float k = app.fetchT > 0.0f ? std::min(1.0f, app.fetchT / 0.5f) * std::min(1.0f, (FETCH_TIME - app.fetchT) / 0.3f)
                                : std::min(1.0f, gMendGlow / 1.0f) * std::min(1.0f, (MEND_GLOW - gMendGlow) / 0.4f);
    float hw = app.lander.radius * 1.5f;
    Vec2 top = at + up * 1400.0f, base = at - up * (app.lander.radius * 0.6f);
    r.setBlend(Renderer2D::Blend::Additive);
    Color clear{c[0], c[1], c[2], 0.0f};
    // (A cone from far overhead, widening down to the hull: dim up there,
    // brightest round the ship, clear at its edges.)
    auto shaft = [&](float w, float aTop, float aBase) {
        Color hi{c[0], c[1], c[2], aTop * k}, lo{c[0], c[1], c[2], aBase * k};
        r.triangleV(top, hi, base + side * w, clear, base, lo);
        r.triangleV(top, hi, base, lo, base - side * w, clear);
    };
    shaft(hw * 1.9f, 0.05f, 0.16f);      // the soft outside
    shaft(hw, 0.10f, 0.34f);             // the shaft itself
    r.setBlend(Renderer2D::Blend::Normal);
}

// R after a crash, adrift with an empty tank, or landed on too little to
// lift off: set down by the last post you traded at, on a world where carbon
// grows, with fuel enough for a hop.
static void rescue() {
    bool crashed = app.state == CRASHED, blown = crashed && gShipBlown;
    int wreckAt = app.stuckIdx;
    if (!crashed) { loseCargo(); app.lander.crash(); }
    int planet;
    float angle;
    rescueSpot(planet, angle);
    parkShip(planet, angle, gDebug.startFuel);
    const Planet& p = app.planets[planet];
    bool waiting = false;
    for (const Lost& d : gLost) waiting = waiting || (crashed && d.planet == wreckAt);
    std::string where = wreckAt == planet ? std::string("by the wreck") : "by the wreck on " + displayName(app.planets[wreckAt]);
    if (blown) {
        // You went up with the ship: the new one grows you again.
        startRegrow();
        showEvent("Rescued", "The locals brought a new ship to " + displayName(p) + ", and it grew you a new body from your genetic code." +
                             (waiting ? " What you carried lies " + where + ": go back for it." : ""));
    } else {
        showEvent("Rescued", "The locals set you down on " + displayName(p) + "." +
                             (waiting ? " What you carried lies " + where + ": go back for it." : " Your cargo is gone; your equipment is not."));
    }
    saveGame();
}

// The last hit is gone: you die, and the ship grows you a new body. What
// you carried stays where you fell. `cause` says what did it.
enum Death { DIED_HURT = 0, DIED_FALL, DIED_AIR };
static void blackout(int cause = DIED_HURT) {
    // What you carried stays where you fell.
    bool left = leaveLost(app.dominantIdx, restingPoint(dominantPlanet(), app.astronaut.pos), app.pack, nullptr);
    for (int i = 0; i < Items::MATERIALS; i++) app.pack[i] = 0;
    app.inventoryDirty = true;
    closeTrade();
    app.spacewalking = false;
    app.astronaut.active = false;
    app.suit = 1.0f;
    app.suitWarned = 0;
    app.airOut = 0.0f;
    app.hits = maxHits();
    startRegrow();
    showEvent(cause == DIED_AIR ? "You ran out of air" : cause == DIED_FALL ? "The fall killed you" : "You were killed",
              std::string("The ship grew you a new body from your genetic code.") +
              (left ? " What you carried lies where you fell: go back for it." : ""));
    saveGame();
}

// Take `n` hits (a bite, a fall, no air); the last one kills.
static void hurt(int n, int cause) {
    if (n <= 0 || !app.spacewalking) return;
    app.hits = std::max(0, app.hits - n);
    app.hurtFlash = 1.0f;
    app.healIn = 0.0f;
    EM_ASM({ if (window.hitsLost) window.hitsLost(); });
    if (app.hits <= 0) { blackout(cause); return; }
    if (app.hits == 1) notice("One hit left: the ship, a trader or a module heals you");
}

// ============================================================================
// Sealed in (the user, 2026-12-08, on building with cement: "Does it work to
// create a shelter on a toxic planet?", then "Yeah, let's do it"). A space
// closed all round by rock or cement is shut off from the world outside:
// while you stand in one the air bar holds (suitRate), whatever the trouble
// out there is. It only holds: nothing fills it but what always did.
//
// The test walks the open space out from the player's chest on a grid fixed
// to the world (so the answer does not flicker as they move), widest way
// first: it finds the way out whose narrowest point is widest, which is the
// gap that has to be shut. No way out within SEAL_REACH: sealed. A way out
// whose narrowest point is small (LEAK_GAP): a leak, and where it is, which
// the game marks while cement is in hand (drawLaserFx). A crack a couple of
// units wide holds (SEAL_GAP): the balls are lumpy, and a seal nobody can
// find the hole in is no fun.
// ============================================================================
static constexpr float SEAL_STEP = 4.0f;        // the grid
static constexpr float SEAL_REACH = 200.0f;     // open this far from you, it is no pocket
static constexpr float SEAL_GAP = 1.0f;         // nearer than this to a wall counts as wall
static constexpr float SEAL_FREE = 14.0f;       // this near you nothing counts as narrow (you stand on a floor)
static constexpr float LEAK_GAP = 10.0f;        // a way out narrower than this either side is a gap to mark

struct Pocket {
    // Sealed: the space itself, a cell out past its edge, where it stands
    // above the ground (in the ground a dug space has its own back: the
    // cave mask), as rows of cells SEAL_STEP square, `local` the first's middle.
    std::vector<App::SealRun> wall;
    std::vector<App::SealQuad> edge;             // ...and the cells the ground line crosses, their corners brought up to it
    bool sealed = false;
    bool leak = false;       // not sealed, by one small gap:
    Vec2 leakAt;             // where (planet-local),
    float gap = 0.0f;        // and how far its walls are from the middle of it
    int cells = 0;           // how much was walked (a test reads it)
};
static Pocket pocketAt(const Planet& p, Vec2 world) {
    const int N = (int)(SEAL_REACH / SEAL_STEP) + 2, W = 2 * N + 1;
    static std::vector<float> clearOf, key;
    static std::vector<int> neck;
    static std::vector<char> done;
    clearOf.assign((size_t)W * W, NAN);
    key.assign((size_t)W * W, -1.0f);
    neck.assign((size_t)W * W, -1);
    done.assign((size_t)W * W, 0);
    Vec2 local = world - p.center;
    Vec2 base(roundf(local.x / SEAL_STEP) * SEAL_STEP, roundf(local.y / SEAL_STEP) * SEAL_STEP);
    auto at = [&](int c) { return base + Vec2((float)(c % W - N), (float)(c / W - N)) * SEAL_STEP; };
    auto clearAt = [&](int c) {
        if (std::isnan(clearOf[c])) clearOf[c] = -p.rockAt(p.center + at(c));
        return clearOf[c];
    };
    Pocket out;
    int start = N * W + N;
    if (clearAt(start) <= 0.0f) return out;
    const float BIG = 1e9f;
    std::priority_queue<std::pair<float, int>> open;
    key[start] = BIG;
    open.push({BIG, start});
    static const int DX[4] = {1, -1, 0, 0}, DY[4] = {0, 0, 1, -1};
    while (!open.empty()) {
        float k = open.top().first;
        int c = open.top().second;
        open.pop();
        if (done[c]) continue;
        done[c] = 1;
        out.cells++;
        int cx = c % W - N, cy = c / W - N;
        if ((float)(cx * cx + cy * cy) * SEAL_STEP * SEAL_STEP > SEAL_REACH * SEAL_REACH) {
            // Out: not a pocket. By a small gap?
            if (neck[c] >= 0 && k < LEAK_GAP) {
                out.leak = true;
                out.leakAt = at(neck[c]);
                out.gap = k;
            }
            return out;
        }
        for (int d = 0; d < 4; d++) {
            int nx = cx + DX[d], ny = cy + DY[d];
            if (nx < -N || nx > N || ny < -N || ny > N) continue;
            int n = (ny + N) * W + nx + N;
            if (done[n]) continue;
            float cl = clearAt(n);
            if (cl <= SEAL_GAP) continue;
            bool free = (float)(nx * nx + ny * ny) * SEAL_STEP * SEAL_STEP < SEAL_FREE * SEAL_FREE;
            float nk = free ? k : std::min(k, cl);
            if (nk <= key[n]) continue;
            key[n] = nk;
            neck[n] = (free || cl >= k) ? neck[c] : n;
            open.push({nk, n});
        }
    }
    out.sealed = true;
    // Its back wall. How deep in the ground each cell corner is (asked once).
    static std::vector<float> deep;
    deep.assign((size_t)(W + 1) * (W + 1), NAN);
    const float h = SEAL_STEP * 0.5f;
    auto corner = [&](int x, int y) { return base + Vec2((float)(x - N), (float)(y - N)) * SEAL_STEP - Vec2(h, h); };
    auto deepAt = [&](int x, int y) {
        float& d = deep[(size_t)y * (W + 1) + x];
        if (std::isnan(d)) d = p.terrainAt(p.center + corner(x, y));
        return d;
    };
    // Bubbles shut in the cement beside it are part of the picture too (or
    // a sealed roof shows sky through them, as if it had a hole): what is
    // open near the space and not reached from outside. `done` takes them.
    static std::vector<char> outside;
    {
        int x0 = W, x1 = -1, y0 = W, y1 = -1;
        for (int c = 0; c < W * W; c++) {
            if (!done[c]) continue;
            x0 = std::min(x0, c % W); x1 = std::max(x1, c % W);
            y0 = std::min(y0, c / W); y1 = std::max(y1, c / W);
        }
        const int M = 8;
        x0 = std::max(1, x0 - M); x1 = std::min(W - 2, x1 + M);
        y0 = std::max(1, y0 - M); y1 = std::min(W - 2, y1 + M);
        static std::vector<int> todo;
        outside.assign((size_t)W * W, 0);
        todo.clear();
        auto seed = [&](int x, int y) {
            int c = y * W + x;
            if (outside[c] || done[c] || clearAt(c) <= SEAL_GAP) return;
            outside[c] = 1;
            todo.push_back(c);
        };
        for (int x = x0; x <= x1; x++) { seed(x, y0); seed(x, y1); }
        for (int y = y0; y <= y1; y++) { seed(x0, y); seed(x1, y); }
        while (!todo.empty()) {
            int c = todo.back(), x = c % W, y = c / W;
            todo.pop_back();
            if (x > x0) seed(x - 1, y);
            if (x < x1) seed(x + 1, y);
            if (y > y0) seed(x, y - 1);
            if (y < y1) seed(x, y + 1);
        }
        // (The outside comes right up to the wall: the cells too near it
        // to have been walked, one step on from those that were.)
        for (int y = y0; y <= y1; y++)
            for (int x = x0; x <= x1; x++) {
                int c = y * W + x;
                if (outside[c] || done[c] || clearAt(c) <= 0.0f) continue;
                bool by = false;
                for (int j = -1; j <= 1 && !by; j++)
                    for (int i = -1; i <= 1 && !by; i++) by = outside[(y + j) * W + x + i] == 1;
                if (by) outside[c] = 2;
            }
        for (int y = y0; y <= y1; y++)
            for (int x = x0; x <= x1; x++) {
                int c = y * W + x;
                if (!done[c] && !outside[c] && clearAt(c) > 0.0f) done[c] = 1;
            }
    }
    for (int y = 1; y < W - 1; y++) {
        int run = 0;
        for (int x = 1; x < W; x++) {
            // A cell out past its edge all round, and another where that
            // is still open or just into the wall (the cracks between the
            // balls, too narrow to have been walked). Never the open air
            // outside: past a thin wall it would stand out of it.
            bool in = false;
            if (x < W - 1 && !outside[y * W + x]) {
                for (int j = -1; j <= 1 && !in; j++)
                    for (int i = -1; i <= 1 && !in; i++) in = done[(y + j) * W + x + i] != 0;
                if (!in && x > 1 && x < W - 2 && y > 1 && y < W - 2 && clearAt(y * W + x) > -2.0f) {
                    for (int j = -2; j <= 2 && !in; j++)
                        for (int i = -2; i <= 2 && !in; i++) in = done[(y + j) * W + x + i] != 0;
                }
            }
            if (in) {
                static const int CX[4] = {0, 1, 1, 0}, CY[4] = {0, 0, 1, 1};
                float d[4];
                int under = 0;
                for (int k = 0; k < 4; k++) { d[k] = deepAt(x + CX[k], y + CY[k]); under += d[k] > 0.0f; }
                if (under == 0) { run++; continue; }
                if (under < 4) {
                    // The ground line runs through it: the corners in the
                    // ground come up to the line, and it is drawn by itself.
                    App::SealQuad q;
                    for (int k = 0; k < 4; k++) {
                        Vec2 c = corner(x + CX[k], y + CY[k]);
                        q.v[k] = d[k] > 0.0f ? c + c.normalize() * d[k] : c;
                    }
                    out.edge.push_back(q);
                }
            }
            if (run > 0) out.wall.push_back({at(y * W + x - run), run});
            run = 0;
        }
    }
    return out;
}

// ============================================================================
// The suit meter (decision 5). One bar; it drains on worlds that are hard
// to be outside on, at a rate set by the kind of world, the sun and shelter.
// ============================================================================
enum Hazard { H_NONE = 0, H_VACUUM, H_COLD, H_HEAT, H_TOXIC };

// How much of the bar a second outside costs at a point, for a stock suit
// (Seals divide it), and what the trouble is.
static float hazardRate(const Planet& p, Vec2 at, bool sheltered, int* hazard) {
    Vec2 up = (at - p.center).normalize();
    Vec2 toSun = (sunWorldPos() - p.center).normalize();
    float sun = smoothstepf(-0.10f, 0.15f, up.dot(toSun));
    float shelter = sheltered ? 0.5f : 1.0f;    // underground: heat and cold at half
    float rate = 0.0f;
    int h = H_NONE;
    switch (p.archetype) {
        case 6: rate = 1.0f / 180.0f; h = H_VACUUM; break;                               // barren: no air
        case 2: rate = (1.0f / 90.0f + (1.0f / 240.0f - 1.0f / 90.0f) * sun) * shelter;   // ice: worst in the dark
                h = H_COLD; break;
        case 1: rate = sun / 90.0f * shelter; h = rate > 1e-4f ? H_HEAT : H_NONE; break;  // desert: only in the sun
        case 5: rate = 1.0f / 90.0f; h = H_TOXIC; break;                                 // exotic: the air itself
        case 3: rate = 1.0f / 60.0f * shelter; h = H_HEAT; break;                        // volcanic: everywhere
        default: break;                                                                  // temperate, jungle
    }
    if (hazard) *hazard = h;
    return rate;
}
static float suitRate(int* hazard) {
    if (!app.spacewalking) { if (hazard) *hazard = H_NONE; return 0.0f; }
    float r = hazardRate(dominantPlanet(), app.astronaut.pos, app.inHole > 0.5f, hazard);
    if (app.sealed) return 0.0f;                 // shut in: the bar holds (the trouble outside is still named)
    return r / Trade::suitScale(app.upgrades[Trade::Seals]);
}

// F on foot: the suit makes air from carbon — five of it fills a quarter of
// the air bar. (Air only: it never heals a hit.)
static void useCarbon() {
    if (!app.spacewalking) return;
    if (app.suit > 0.97f) { notice("Your air is full"); return; }
    if (app.pack[Trade::CARBON] < 5) { notice("Needs 5 carbon (gather plants with the beam)"); return; }
    app.pack[Trade::CARBON] -= 5;
    app.inventoryDirty = true;
    app.suit = std::min(1.0f, app.suit + 0.25f * (wears(Charm::DEEP_BREATH) ? Charm::BREATH : 1.0f));
    notice("Made air from 5 carbon");
}

// Parked, the ship makes fuel by itself from the carbon you carry
// (gDebug.fuelPerCarbon a piece, one piece every REFINE_EVERY seconds) until
// the tank is full. The user, 2026-12-07, picking this over holding F ("the
// fuel system is a little weird"). From the hold first, and while you are
// aboard from your pack too, all but CARBON_KEEP (what is on you is your
// air). Out on foot it goes on with what is in the hold. Not in flight: out
// there the carbon you carry is no use until you land somewhere. (Until
// 2026-12-07, F held aboard did this, one piece at a time.)
static constexpr float REFINE_EVERY = 0.6f;
static constexpr int CARBON_KEEP = 5;
static int refinable() {
    return app.hold[Trade::CARBON] + (app.spacewalking ? 0 : std::max(0, app.pack[Trade::CARBON] - CARBON_KEEP));
}
static void updateRefinery(float dt) {
    float room = maxFuel() - app.lander.fuel;
    bool can = app.state == LANDED && app.broken == 0 && gCrashT < 0.0f && app.lander.ignition <= 0.0f &&
               room >= 0.5f && refinable() > 0;
    if (can) {
        if (!app.refining) {
            app.refining = true;
            EM_ASM({ window.SHIP_REFINING = 1; });
            app.refineIn = REFINE_EVERY;
            app.refineCarbon = 0;
            app.refineMade = 0.0f;
        }
        app.refineIn -= dt;
        float per = std::max(0.1f, gDebug.fuelPerCarbon);
        while (app.refineIn <= 0.0f && room >= 0.5f && refinable() > 0) {
            (app.hold[Trade::CARBON] > 0 ? app.hold : app.pack)[Trade::CARBON]--;
            app.inventoryDirty = true;
            float made = std::min(room, per);
            app.lander.fuel += made;
            room -= made;
            app.refineCarbon++;
            app.refineMade += made;
            app.flags |= App::F_FUELED;
            app.refineIn += REFINE_EVERY;
        }
        return;
    }
    if (!app.refining) return;
    app.refining = false;
    EM_ASM({ window.SHIP_REFINING = 0; });
    if (app.refineCarbon > 0) {
        bool full = app.lander.fuel >= maxFuel() - 0.5f;
        notice("The ship made " + std::to_string((int)lroundf(app.refineMade)) + " fuel from " +
               std::to_string(app.refineCarbon) + " carbon" + (full ? ": the tank is full" : ""));
        if (app.state == LANDED) saveGame();
    }
}

// Landed with less than this in the tank, the ship cannot get anywhere: R
// calls for a rescue, as it does adrift with an empty one.
static constexpr float LANDED_DRY = 6.0f;
static bool landedDry() {
    return app.state == LANDED && !app.spacewalking && app.lander.fuel < LANDED_DRY;
}

static void updateSuit(float dt) {
    // Air full again in a couple of seconds aboard the ship, at a trader's
    // stall, or in a room (anyone's); hits come back there one at a time.
    bool refill = !app.spacewalking || app.nearPost >= 0 || app.inRoom >= 0;
    if (refill) {
        app.suit = std::min(1.0f, app.suit + dt / 2.0f);
        app.airOut = 0.0f;
        if (app.hits < maxHits()) {
            app.healIn -= dt;
            if (app.healIn <= 0.0f) {
                app.hits++;
                app.healIn = 0.45f;
                EM_ASM({ if (window.hitsGained) window.hitsGained(); });
            }
        }
    } else {
        app.suit = std::max(0.0f, app.suit - suitRate(nullptr) * dt);
        app.healIn = 0.0f;
    }
    if (app.suit > 0.5f) app.suitWarned = 0;
    if (!app.spacewalking) return;
    if (app.suit < 0.25f && app.suitWarned < 1 && suitRate(nullptr) > 0.0f) {
        app.suitWarned = 1;
        showEvent("Air at 25%", "Head back to the ship, a trader or a module, or press F to make air from carbon.");
    }
    // (Where the air can be breathed, an empty bar does no harm.)
    if (app.suit <= 0.0f && suitRate(nullptr) > 0.0f) {
        if (app.suitWarned < 2) {
            app.suitWarned = 2;
            app.airOut = 0.0f;
            showEvent("Out of air", "You lose a hit every " + std::to_string((int)lroundf(gDebug.airHurt)) +
                                    " seconds until you get back to the ship, a trader or a module.");
        }
        app.airOut += dt;
        if (app.airOut >= std::max(0.5f, gDebug.airHurt)) {
            app.airOut = 0.0f;
            hurt(1, DIED_AIR);
        }
    } else {
        app.airOut = 0.0f;
    }
}

// Is the player shut in (pocketAt)? Looked at five times a second on foot;
// two looks running have to agree before it changes. Says so when it does:
// what it means the first time, a word after that, and that it has come open
// where that matters (a world whose air bar drains).
static void updateSeal(float dt) {
    app.sealSaidIn -= dt;
    {
        float want = app.sealed && app.spacewalking ? 1.0f : 0.0f, step = dt / 0.35f;
        app.sealShown = fabsf(want - app.sealShown) <= step ? want : app.sealShown + (want > app.sealShown ? step : -step);
    }
    auto set = [](bool sealed) {
        if (sealed == app.sealed) return;
        app.sealed = sealed;
        EM_ASM({ window.SEALED = $0; }, sealed ? 1 : 0);
    };
    if (!app.spacewalking) {
        set(false);
        app.leak = false;
        app.sealVotes = 0;
        return;
    }
    app.sealIn -= dt;
    if (app.sealIn > 0.0f) return;
    app.sealIn = 0.2f;
    const Planet& p = dominantPlanet();
    Vec2 up = (app.astronaut.pos - p.center).normalize();
    Pocket k = pocketAt(p, app.astronaut.pos + up * Astronaut::BODY_UP);
    app.leak = k.leak;
    app.leakAt = k.leakAt;
    app.leakGap = k.gap;
    if (k.leak && app.building && !app.leakTold) {
        app.leakTold = true;
        notice("The blue ring marks a gap: spray it shut to seal this space");
    }
    if (k.sealed) {                               // (kept while it fades out)
        app.sealWall.swap(k.wall);
        app.sealEdge.swap(k.edge);
    }
    if (k.sealed == app.sealed) { app.sealVotes = 0; return; }
    if (++app.sealVotes < 2) return;
    app.sealVotes = 0;
    set(k.sealed);
    if (app.inRoom >= 0) return;                 // (a module says what it does for you itself)
    int hazard = H_NONE;
    hazardRate(p, app.astronaut.pos, false, &hazard);
    if (k.sealed) {
        if (!app.sealTold) {
            app.sealTold = true;
            showEvent("Sealed in", hazard != H_NONE
                ? "This space is shut all round, so your air holds for as long as it stays shut. It does not fill: that takes carbon (F), the ship, a trader or a module."
                : "This space is shut all round. On a world that drains your air, a space like this holds it for as long as it stays shut.");
        } else if (app.sealSaidIn <= 0.0f) {
            notice("Sealed in: your air holds");
        }
        app.sealSaidIn = 6.0f;
    } else if (hazard != H_NONE && app.sealSaidIn <= 0.0f) {
        notice("The seal is open: your air is draining again");
        app.sealSaidIn = 6.0f;
    }
}

// ============================================================================
// Night crawlers, cave bats and the blade. After dark, on any world with
// life on it (not the airless moons), crawlers come up out of the ground some
// way off and hunt the player on foot: stalk, crouch (the tell), pounce. In
// the natural caves, day or night, bats hang beside the stalactites; come
// down into their cave and they wake, circle, flare their eyes (the tell) and
// dive. A bite is a piece of the suit meter — the one bar (decision 5): no
// health bar. The blade is the other hand tool (Q, or 2): each
// click is a cut across the line to the cursor, any direction. A hit freezes
// the fight for an instant and pushes you back; cutting DOWN onto one in
// mid-air bounces you off it (a pogo). Two cuts kill a crawler, one a bat;
// each leaves a little carbon — air for the suit. Crawlers don't come up
// near a trading post and dig back in at the edge of its paving, don't come
// up under you when you are underground, and dig back in when the sun
// reaches them.
// ============================================================================
static constexpr float NIGHT_SPAWN = -0.12f;        // sun height (dot) below which they come up
static constexpr float SWORD_CUT = 0.17f;           // seconds the blade takes across the arc
// ...then the arm comes back to the guard in Astronaut::SWORD_BACK of that.
// A click during the return starts the next cut at once; one during the cut
// is kept and starts the next as soon as it ends.
static constexpr float SWORD_DONE = SWORD_CUT * (1.0f + Astronaut::SWORD_BACK);
static constexpr float SWORD_REACH = 46.0f;         // from the chest to a target's edge
static constexpr float SWORD_HALF = 48.0f;          // degrees either side of the aim it catches (to a target's edge)
static constexpr float SWORD_FOLLOW = 26.0f;        // how fast the held blade comes round to the cursor (per second)
static constexpr float SWORD_COMBO = 0.25f;         // a cut this soon after the last one comes back the other way
// The blade is carried at a guard. A cut puts it on the cursor, where it
// stays for gDebug.swordReady seconds after the last one, then goes back.
static constexpr float SWORD_RAISE = 0.12f;         // seconds from the guard onto the cursor (a cut: at once)
static constexpr float SWORD_LOWER = 0.45f;         // seconds back to the guard
static constexpr float SWORD_LIGHT_CUT = 12.0f;     // how much further the sword's light reaches on a cut (world units)
static constexpr float HIT_STOP = 0.06f;            // seconds the fight freezes on a hit
static constexpr float CRAWLER_POST_CLEAR = 450.0f; // none come up this near a post (along the ground)
static constexpr int CRAWLER_CARBON = 2;            // what one leaves
static constexpr int BAT_CARBON = 1;
static constexpr float BAT_ROOST_RANGE = 520.0f;    // roosts this near someone underground get a bat
static constexpr int SERPENT_CARBON = 6;            // what a sea serpent leaves
// Hits a bite takes: a crawler's and a bat's gDebug.biteHits, a serpent's
// one more. (kind: 0 crawler, 1 bat, 2 serpent)
static int biteHits(int kind) {
    int n = (int)lroundf(gDebug.biteHits);
    return n <= 0 ? 0 : kind == 2 ? n + 1 : n;
}
static constexpr float SERPENT_DEEP = 110.0f;       // water this deep can hide one (a sea or a lake, not a pond)
static constexpr float SERPENT_BACK = 300.0f;       // seconds before another comes, once one is killed
// (The names the player reads have changed and the code's have not: the
// beam's collecting is the laser here, its digging the cutter, the blade the
// sword.)
static constexpr int TOOL_SWORD = 1;

// How high the sun stands at a point on a world (-1..1: the dot of "up" there
// with the way to the sun; < 0 is night).
static float sunHeight(const Planet& p, Vec2 local) {
    Vec2 toSun = (sunWorldPos() - p.center).normalize();
    return local.normalize().dot(toSun);
}

static bool crawlersLive(const Planet& p) { return p.archetype != 6 && gDebug.crawlers > 0.0f; }

// Their tones on a world: its dark ground-clutter color pulled toward a
// night violet, and a shade of that.
static void crawlerTones(const Planet& p, float body[3], float shade[3]) {
    static const float NIGHT[3] = {0.22f, 0.16f, 0.27f};
    for (int i = 0; i < 3; i++) {
        body[i] = p.look.fgTint[i] * 0.5f + NIGHT[i] * 0.5f;
        shade[i] = body[i] * 0.62f;
    }
}

// A sea serpent's: dark as the deep water it comes out of, with a paler back.
static void serpentTones(const Planet& p, float back[3], float body[3]) {
    for (int i = 0; i < 3; i++) {
        body[i] = p.look.fgTint[i] * 0.55f + p.look.waterDeep[i] * 0.30f;
        back[i] = body[i] + (0.78f - body[i]) * 0.40f;
    }
}
// One comes: somewhere in deep water off to one side of a swimmer and below
// them, out of reach for the moment. False if the water round here is not
// deep enough to hide one.
static bool spawnSerpent(const Planet& p, Vec2 me) {
    if (!p.sea) return false;
    float perDeg = std::max(1.0f, p.baseRadius) * DEG2RAD, here = atan2d(me.y, me.x), top = p.seaRadius();
    for (int tries = 0; tries < 16; tries++) {
        float a = here + (fxRand() < 0.5f ? -1.0f : 1.0f) * (250.0f + 270.0f * fxRand()) / perDeg;
        float deep = top - p.surfaceRadius(a);
        if (deep < SERPENT_DEEP) continue;
        float r = top - (45.0f + fxRand() * (deep - 70.0f));        // well under the surface, off the bed
        Vec2 at(cosd(a) * r, sind(a) * r);
        if (!Serpent::swims(p, at)) continue;
        Serpent s;
        s.spawn(at, (unsigned int)(fxRand() * 1e6f) + 1u);
        app.serpents.push_back(s);
        return true;
    }
    return false;
}

// Clods of earth around a point on the ground (a crawler coming up or going
// down).
static void crawlerDirt(const Planet& p, Vec2 local, int n) {
    Vec2 up = local.normalize(), side(-up.y, up.x);
    float body[3], shade[3];
    crawlerTones(p, body, shade);
    float dirt[3] = {shade[0] * 0.9f + 0.06f, shade[1] * 0.9f + 0.05f, shade[2] * 0.9f + 0.03f};
    Vec2 at = p.center + local - up * NearField::WALK_DROP;
    for (int i = 0; i < n; i++) {
        Vec2 v = up * (0.8f + 1.4f * fxRand()) + side * ((fxRand() - 0.5f) * 2.4f);
        spawnParticle(at + side * ((fxRand() - 0.5f) * 16.0f), v, 0.5f + 0.4f * fxRand(), 1.2f + 1.3f * fxRand(), dirt, 7);
    }
}

// Is there cement between a point by a module (planet-local) and the module's
// hull: CEMENT_SKIN of it or more on the straight way to the nearest of its
// plating? What comes out at night cannot tear through that (the crawler
// loop): cement sprayed over a module on the surface keeps it, as burying it
// does. It has to cover the place they land on; a bare roof is still torn.
static constexpr float CEMENT_SKIN = 4.0f;
static bool cementCovers(const Planet& p, const Planet::Room& room, Vec2 from) {
    Vec2 f = room.frame(from);
    Vec2 on(std::clamp(f.x, -Planet::Room::W * 0.5f, Planet::Room::W * 0.5f),
            std::clamp(f.y, -Planet::Room::H * 0.5f, Planet::Room::H * 0.5f));
    Vec2 to = room.unframe(on), d = to - from;
    float len = d.length(), thick = 0.0f;
    const float step = 1.0f;
    for (float t = 0.0f; t <= len; t += step)
        if (p.builtAt(p.center + from + d * (len > 1e-3f ? t / len : 0.0f)) > 0.0f) thick += step;
    return thick >= CEMENT_SKIN;
}
// A scatter of cement grit (a claw at it, planet-local).
static void cementGrit(const Planet& p, Vec2 local, int n) {
    Vec2 up = local.normalize(), side(-up.y, up.x);
    const float grey[3] = {0.74f, 0.74f, 0.71f};
    Vec2 at = p.center + local - up * NearField::WALK_DROP;
    for (int i = 0; i < n; i++) {
        Vec2 v = up * (0.6f + 1.2f * fxRand()) + side * ((fxRand() - 0.5f) * 2.6f);
        spawnParticle(at, v, 0.35f + 0.3f * fxRand(), 1.0f + 1.2f * fxRand(), grey, 7);
    }
}

// Try to bring one up somewhere off to one side of the player, out of sight:
// on dry, dark ground, clear of the posts.
static bool spawnCrawler(const Planet& p, Vec2 playerLocal) {
    float pr = playerLocal.length();
    if (pr < 1.0f) return false;
    float pa = atan2d(playerLocal.y, playerLocal.x);
    for (int tries = 0; tries < 4; tries++) {
        float side = fxRand() < 0.5f ? -1.0f : 1.0f;
        float along = 430.0f + 220.0f * fxRand();
        float a = pa + side * along / pr * RAD2DEG;
        if (p.overWater(a)) continue;
        Vec2 up(cosd(a), sind(a));
        if (sunHeight(p, up) > NIGHT_SPAWN * 0.5f) continue;
        float toPost = 0.0f;
        if (Outposts::nearest(p, p.center + up * p.surfaceRadius(a), &toPost) >= 0 &&
            fabsf(toPost) < CRAWLER_POST_CLEAR)
            continue;
        // Feet on the rock: come down from above the outline to the first
        // solid ground.
        float r = p.surfaceRadius(a) + 30.0f;
        int k = 0;
        while (k < 120 && p.rockAt(p.center + up * r) < -Crawler::FOOT_R) { r -= 2.0f; k++; }
        if (k >= 120) continue;
        Crawler c;
        c.spawn(up * r, (unsigned int)(fxRand() * 1e6f) + 1u, 1.15f + 0.3f * fxRand());
        app.crawlers.push_back(c);
        crawlerDirt(p, c.local, 10);
        return true;
    }
    return false;
}

// Charm::LEECH: every LEECH_KILLS-th kill gives a hit back (motes of it come
// to you from where the thing died, `at`, as drawn).
static void leechKill(Vec2 at) {
    if (!wears(Charm::LEECH) || app.hits >= maxHits()) return;
    if (++app.leechKills < Charm::LEECH_KILLS) return;
    app.leechKills = 0;
    app.hits++;
    EM_ASM({ if (window.hitsGained) window.hitsGained(); });
    const Charm::Def& d = Charm::def(Charm::LEECH);
    const float col[3] = {d.r, d.g, d.b};
    for (int i = 0; i < 7; i++)
        spawnParticle(at, Vec2(fxRand() - 0.5f, fxRand() - 0.5f) * 2.6f, 1.6f, 2.0f, col, 1);
}

// XP for a kill: the feed says how much; a new level fills your health,
// says what it gave, and is saved.
static void saveGame();
static void gainXp(int n) {
    int before = playerLevel();
    app.xp += n;
    EM_ASM({ if (window.notifyXp) window.notifyXp($0); }, n);
    int now = playerLevel();
    if (now <= before) return;
    app.hits = maxHits();
    EM_ASM({ if (window.hitsGained) window.hitsGained(); });
    showEvent("Level " + std::to_string(now),
              "Your suit takes one more hit: " + std::to_string(maxHits()) + " in all. Health refilled.");
    saveGame();
    // A ring of light goes out from you.
    const Planet& p = dominantPlanet();
    Vec2 me = app.astronaut.pos, up = (me - p.center).normalize();
    Vec2 chest = me + up * (Astronaut::BODY_UP - NearField::WALK_DROP);
    static const float GOLD[3] = {1.0f, 0.84f, 0.43f};
    for (int i = 0; i < 28; i++) {
        float ang = i * (360.0f / 28.0f);
        spawnParticle(chest, Vec2(cosd(ang), sind(ang)) * (2.6f + 0.6f * fxRand()), 0.7f + 0.3f * fxRand(), 2.2f, GOLD, 0);
    }
}

// The blade (the other hand tool, beside the beam). Drawn, it is carried at a
// guard and you turn to face the cursor; a click cuts across the line to
// the cursor, and the blade stays pointed at it for a while afterwards.
static bool inNaturalCave();
static void updateSword(float dt, bool live) {
    Astronaut& a = app.astronaut;
    bool click = Input::takeClick();     // (taken every frame: a click made with the laser out is not saved up)
    if (gifting()) {
        // The blade, given: held lit straight up over the head.
        a.swordOut = true;
        a.swing = -1.0f;
        a.faceAim = false;
        a.swordPoint = std::min(1.0f, a.swordPoint + dt / 0.25f);
        a.swordAng = 180.0f * (float)a.facing;
        app.swordT = -1.0f;
        app.swordGlow = 1.0f;
        app.swordQueued = false;
        return;
    }
    a.swordOut = app.spacewalking && app.toolMode == TOOL_SWORD && !app.placing;
    // (Drawn in a cave: the task line's step for it is done.)
    if (a.swordOut && !(app.flags & App::F_BLADED) && inNaturalCave()) app.flags |= App::F_BLADED;
    a.bladeScale = wears(Charm::LONG_EDGE) ? Charm::EDGE_REACH : 1.0f;
    a.faceAim = false;
    if (!a.swordOut) app.swordQueued = false;
    if (!app.spacewalking) {
        app.swordT = -1.0f; a.swing = -1.0f; app.swordGlow = 0.0f; a.swordPoint = 0.0f;
        return;
    }
    const Planet& p = dominantPlanet();
    if (app.swordT >= 0.0f) {
        app.swordT += dt;
        if (app.swordT >= SWORD_DONE) { app.swordT = -1.0f; app.swordRest = 0.0f; }
    } else {
        app.swordRest += dt;
    }
    // Its light underground swells a little on a cut: up quickly, down
    // slowly, so cut after cut it holds instead of pulsing.
    {
        bool lit = app.swordT >= 0.0f && app.swordT < SWORD_CUT;
        app.swordGlow += ((lit ? 1.0f : 0.0f) - app.swordGlow) * (1.0f - expf(-dt * (lit ? 14.0f : 3.5f)));
    }
    float mx = Input::getMouseX(), my = Input::getMouseY();
    bool ready = app.swordT < 0.0f || app.swordT >= SWORD_CUT;
    bool can = live && a.swordOut && mx >= 0.0f && !app.mapMode && app.tradePost < 0;
    bool cutting = app.swordT >= 0.0f && app.swordT < SWORD_CUT;

    // Where the cursor is from the shoulder (as drawn), as the figure
    // measures the blade: degrees from straight down, + toward screen right.
    Vec2 up = (a.pos - p.center).normalize(), tangent(-up.y, up.x);
    Vec2 cursor = can ? screenToWorld(mx, my) : a.pos;
    float pointAt = a.swordAng;
    if (can) {
        Vec2 v = cursor - (a.pos + up * 4.25f);
        if (v.length() > 5.0f) pointAt = atan2d(v.dot(tangent), -v.dot(up));    // (closer than that, it can't say)
        // Turn to face it. Walking the other way then backs you off (not
        // mid-cut: a cut stays the way it was made; nor sliding: that goes
        // feet first).
        a.faceAim = true;
        float side = (cursor - a.pos).dot(tangent);
        if (!cutting && !a.sliding && fabsf(side) > 3.0f) a.facing = side > 0.0f ? 1 : -1;
    } else {
        // Nothing to point at (a phone with the aim stick let go): held
        // forward, turning with you.
        if (a.swordAng * (float)a.facing < 0.0f) a.swordAng = -a.swordAng;
        pointAt = Astronaut::SWORD_REST * (float)a.facing;
    }
    // The held blade comes round after it, the short way — but a big move
    // that would take it down through the body goes over the top instead.
    {
        float d = fmodf(pointAt - a.swordAng + 540.0f, 360.0f) - 180.0f;
        float to = a.swordAng + d;
        if (fabsf(d) > 100.0f && to > -180.0f && to < 180.0f && (to > 0.0f) != (a.swordAng > 0.0f))
            d += d > 0.0f ? -360.0f : 360.0f;
        a.swordAng += d * (1.0f - expf(-dt * SWORD_FOLLOW));
        a.swordAng = fmodf(a.swordAng + 540.0f, 360.0f) - 180.0f;
    }

    if (click && can && !ready) app.swordQueued = true;
    if ((click || app.swordQueued) && can && ready) {
        // Straight after another cut, this one comes back the other way.
        a.swingDir = (app.swordT >= 0.0f || app.swordRest < SWORD_COMBO) ? -a.swingDir : 1;
        app.swordQueued = false;
        app.swordT = 0.0f;
        app.swingId++;
        app.swordLocal = cursor - p.center;
        a.swingAng = pointAt;
        // Turn to face the cut (sliding, you keep going feet first and cut
        // over your shoulder).
        float side = (cursor - a.pos).dot(tangent);
        if (!a.sliding && fabsf(side) > 3.0f) a.facing = side > 0.0f ? 1 : -1;
    }
    // Guard or pointed: on the cursor through a cut and for a while after
    // the last one, as long as there is a cursor to point at.
    if (app.swordT >= 0.0f) a.swordPoint = 1.0f;
    else if (can && app.swordRest < gDebug.swordReady) a.swordPoint = std::min(1.0f, a.swordPoint + dt / SWORD_RAISE);
    else a.swordPoint = std::max(0.0f, a.swordPoint - dt / SWORD_LOWER);
    if (app.swordT < 0.0f) { a.swing = -1.0f; return; }
    a.swing = app.swordT / SWORD_CUT;
    if (app.swordT > SWORD_CUT * 0.85f) return;      // the blade has gone past

    // What the blade catches: within reach of the chest, inside the arc.
    // The cursor is a drawn point; physically it is WALK_DROP above that.
    Vec2 chest = a.pos - p.center + up * Astronaut::BODY_UP;
    Vec2 aim = app.swordLocal + up * NearField::WALK_DROP - chest;
    if (aim.length() < 1.0f) aim = tangent * (float)a.facing;
    aim = aim.normalize();
    // Does the blade reach a target with this center and radius? (The push
    // it gets, out of `push`.)
    auto reaches = [&](Vec2 center, float radius, Vec2& push) {
        Vec2 rel = center - chest;
        float d = rel.length();
        if (d > SWORD_REACH * a.bladeScale + radius) return false;
        // (Off the aim by more than the arc, less how wide the target
        // looks from here: its near edge is what the blade has to reach.)
        if (d > 14.0f && acosf(std::clamp(rel.dot(aim) / d, -1.0f, 1.0f)) * RAD2DEG -
                             asinf(std::min(1.0f, radius / d)) * RAD2DEG > SWORD_HALF)
            return false;
        push = d > 1.0f ? rel * (1.0f / d) : aim;
        return true;
    };
    static const float EYE[3] = {1.0f, 0.42f, 0.18f};
    float body[3], shade[3];
    crawlerTones(p, body, shade);
    // Where a hit is drawn (things on the walking line are drawn that far
    // down), its sparks, and on a kill a puff of it, the last of the eyes'
    // glow and the carbon it leaves.
    auto struck = [&](Vec2 center, Vec2 push, bool killed, int carbon, float puff, int xp) {
        Vec2 at = p.center + center - center.normalize() * NearField::WALK_DROP;
        for (int i = 0; i < 9; i++) {
            Vec2 v = push * (1.0f + 2.0f * fxRand()) + Vec2(fxRand() - 0.5f, fxRand() - 0.5f) * 2.5f;
            spawnParticle(at, v, 0.25f + 0.2f * fxRand(), 1.6f, a.livery.glow, 0);
        }
        if (!killed) return;
        for (int i = 0; i < 10; i++)
            spawnParticle(at, Vec2(fxRand() - 0.5f, fxRand() - 0.5f) * 1.6f, 0.9f + 0.5f * fxRand(),
                          (5.0f + 4.0f * fxRand()) * puff, body, 3);
        for (int i = 0; i < 6; i++)
            spawnParticle(at, Vec2(fxRand() - 0.5f, fxRand() - 0.2f) * 2.0f, 0.5f + 0.3f * fxRand(), 1.4f, EYE, 2);
        int got = addItem(Trade::CARBON, carbon);
        for (int i = 0; i < got * 2; i++)
            spawnParticle(at, Vec2(fxRand() - 0.5f, fxRand() - 0.5f) * 3.0f, 2.0f, 2.2f, p.look.flora, 1);
        leechKill(at);
        gainXp(xp);
    };
    bool landed = false;
    for (Crawler& c : app.crawlers) {
        Vec2 push;
        if (!c.hittable() || c.swingHit == app.swingId || !reaches(c.bodyCenter(), c.radius(), push)) continue;
        c.swingHit = app.swingId;
        struck(c.bodyCenter(), push, c.hit(push), CRAWLER_CARBON, 1.0f, XP_CRAWLER);
        landed = true;
    }
    for (Bat& b : app.bats) {
        Vec2 push;
        if (!b.hittable() || b.swingHit == app.swingId || !reaches(b.local, b.radius(), push)) continue;
        b.swingHit = app.swingId;
        bool killed = b.hit(push);
        if (killed) app.batGone[app.dominantIdx * 1000000 + b.roostId] = app.worldFrames / 60.0 + gDebug.batBack * 60.0;
        struck(b.local, push, killed, BAT_CARBON, 0.6f, XP_BAT);
        landed = true;
    }
    for (Serpent& q : app.serpents) {
        // Its head, or its body a little way back.
        Vec2 push;
        if (!q.hittable() || q.swingHit == app.swingId) continue;
        int where = -1;
        for (int j : {0, 3, 6})
            if (where < 0 && reaches(q.joint[j], j == 0 ? q.radius() : 7.0f, push)) where = j;
        if (where < 0) continue;
        q.swingHit = app.swingId;
        bool killed = q.hit(push);
        if (killed) app.serpentBackAt = app.worldFrames / 60.0 + SERPENT_BACK;
        struck(q.joint[where], push, killed, SERPENT_CARBON, 1.6f, XP_SERPENT);
        landed = true;
    }
    // The nests of an infested world: the blade is what cuts them out.
    for (int i = 0; i < (int)p.nests.size(); i++) {
        const Planet::Nest& n = p.nests[i];
        Vec2 push;
        if (n.hp <= 0 || n.swingHit == app.swingId || !infestOn() ||
            !reaches(Infestation::heart(p, n) - p.center, Infestation::radius(n), push))
            continue;
        cutNest(i, push);
        landed = true;
    }
    // The others' (online): cut here as if they were mine — the hit shows
    // at once and what it leaves is mine — and the cut goes to the owner's
    // game, which has the creature itself take it.
    for (Net::Foe& f : Net::foes) {
        if (f.planet != app.dominantIdx || f.orphan || !f.placed || f.swingHit == app.swingId) continue;
        Vec2 push, center;
        bool killed = false;
        if (f.kind == Net::CRAWLER) {
            if (!f.c.hittable() || !reaches(f.c.bodyCenter(), f.c.radius(), push)) continue;
            center = f.c.bodyCenter();
            killed = f.c.hit(push);
            struck(center, push, killed, CRAWLER_CARBON, 1.0f, XP_CRAWLER);
        } else if (f.kind == Net::BAT) {
            if (!f.b.hittable() || !reaches(f.b.local, f.b.radius(), push)) continue;
            center = f.b.local;
            killed = f.b.hit(push);
            if (killed) app.batGone[app.dominantIdx * 1000000 + f.b.roostId] = app.worldFrames / 60.0 + gDebug.batBack * 60.0;
            struck(center, push, killed, BAT_CARBON, 0.6f, XP_BAT);
        } else {
            if (!f.s.hittable()) continue;
            int where = -1;
            for (int j : {0, 3, 6})
                if (where < 0 && reaches(f.s.joint[j], j == 0 ? f.s.radius() : 7.0f, push)) where = j;
            if (where < 0) continue;
            center = f.s.joint[where];
            killed = f.s.hit(push);
            if (killed) app.serpentBackAt = app.worldFrames / 60.0 + SERPENT_BACK;
            struck(center, push, killed, SERPENT_CARBON, 1.6f, XP_SERPENT);
        }
        f.swingHit = app.swingId;
        f.hold = 0.5f;
        Net::hitsOut.push_back({f.owner, f.key, push});
        Net::sendTimer = 0.0f;          // (now, not at the next tenth of a second)
        landed = true;
    }
    if (!landed) return;
    // The feel of a hit: the fight stops dead for an instant, and you are
    // pushed back off what you hit — unless you cut down onto it from the
    // air, which bounces you up off it.
    app.hitStop = HIT_STOP;
    float vUp = a.vel.dot(up);
    if (!a.grounded && aim.dot(up) < -0.55f) {
        float bounce = gDebug.jumpSpeed * 1.05f;
        a.vel = a.vel + up * (bounce - vUp);
        a.jumpGrace = 8.0f;
    } else {
        float along = aim.dot(tangent);
        a.vel = a.vel - tangent * (along * 1.4f);
    }
}

// A bite (from a crawler or a bat whose body is at `from`): `n` hits, a red
// flash, and a shove away from it.
static void takeBite(Vec2 from, int n) {
    Astronaut& a = app.astronaut;
    const Planet& p = dominantPlanet();
    Vec2 me = a.pos - p.center, up = me.normalize();
    Vec2 rel = me + up * Astronaut::BODY_UP - from;
    float d = rel.length();
    app.biteCooldown = 1.2f;
    Vec2 away = d > 1.0f ? rel * (1.0f / d) : up;
    a.vel = a.vel + away * 2.2f + up * 1.2f;
    a.jumpGrace = 6.0f;
    a.grounded = false;
    if (!app.bittenOnce) {
        app.bittenOnce = true;
        notice("Bitten! Each bite takes a hit: watch for the tell, then cut");
    }
    hurt(n, DIED_HURT);
}

// ============================================================================
// Falling on foot. (The user, 2026-12-03: "Let's add fall damage at certain
// velocities for the walking player." The numbers are mine.) A landing out
// of the air is measured by how fast the boots hit the floor, straight into
// it (Astronaut::landed: so coming down on a slope glances off it, and a
// slide that runs into level ground is not a fall). Up to gDebug.fallSafe
// costs nothing; past it, a piece of the suit meter that grows with the
// square of the excess: on the home world (measured), 1% for a fall of 150
// units, 8% for 200, a fifth for 260, a third for 330, the whole of a full
// meter for about 550. The speed is the point, not the height: a low-gravity moon lets you
// drop far further, a heavy world less, and the jetpack fired on the way
// down is how you come down from high safely. Water under you takes it, as
// deep as it is (Astronaut::wet). A meter that runs out is the usual
// blackout (updateSuit).
// ============================================================================
static float fallShare(float speed) {
    float over = speed - gDebug.fallSafe;
    if (over <= 0.0f) return 0.0f;
    return (0.06f * over + 0.03f * over * over) * gDebug.fallHurt;
}
// ...in hits: a share of a whole life of five, rounded so that the bumps the
// old meter barely felt (under a twentieth) cost nothing. On the home world
// a fall of about 190 units is the first hit, 330 two, 420 three, 550 all five.
static int fallHits(float share) {
    if (share <= 0.0f) return 0;
    return std::max(0, (int)floorf(share * 5.0f + 0.75f));
}
static void takeFall(float dt, float downWas) {
    Astronaut& a = app.astronaut;
    float speed = a.landed;
    float air = app.airTime;
    // Set down on a module's roof or floor after the step (keepOnFloors),
    // not by the rock: how fast it was coming down.
    if (speed <= 0.0f && a.grounded && air > 0.0f) speed = std::max(0.0f, downWas);
    // (Climbing, hanging and swimming are not falling.)
    bool held = app.climb != 0 || app.hanging || a.wet > 0.3f;
    app.airTime = a.grounded || held ? 0.0f : app.airTime + dt;
    if (speed <= 0.0f || air < 0.15f) return;
    app.lastLanding = speed;
    float share = fallShare(speed) * (1.0f - a.wet);
    int lose = fallHits(share);
    app.lastFall = (float)lose;
    const Planet& p = dominantPlanet();
    Vec2 up = (a.pos - p.center).normalize(), side(-up.y, up.x);
    // The ground kicked up, out to both sides of the boots: a little for any
    // hard landing, a lot for one that hurt.
    float hard = (speed - 3.6f) / 4.0f;
    if (hard > 0.0f && a.wet < 0.3f) {
        Vec2 feet = a.pos - up * NearField::WALK_DROP;
        float g[3];
        p.groundTone(a.pos - up * 6.0f, g);
        const float col[3] = {g[0] * 0.85f, g[1] * 0.85f, g[2] * 0.85f};
        int n = std::min(18, 4 + (int)(hard * 10.0f));
        for (int i = 0; i < n; i++) {
            float s = i % 2 ? 1.0f : -1.0f, k = 0.5f + fxRand();
            spawnParticle(feet + side * (s * (2.0f + 6.0f * fxRand())),
                          side * (s * k * std::min(3.0f, 0.6f + hard)) + up * (0.3f + 0.9f * fxRand() * std::min(1.0f, hard)),
                          0.35f + 0.3f * fxRand(), 0.8f + 0.8f * fxRand(), col, 7);
        }
    }
    if (lose <= 0) return;
    if (!app.fellOnce) {
        app.fellOnce = true;
        notice("A hard landing! A long fall takes hits: the jetpack slows you on the way down");
    }
    hurt(lose, DIED_FALL);
}

// Charm::SPINES: what has just bitten you takes a cut for it, as from the
// blade, and is thrown back. `hit` does that to the creature at `center`
// (planet-local), pushed along what it is given, and says whether it died;
// what it leaves is yours.
template <class HitFn> static void spines(const Planet& p, Vec2 center, int carbon, int xp, HitFn hit) {
    if (!wears(Charm::SPINES)) return;
    Vec2 me = app.astronaut.pos - p.center;
    Vec2 push = center - (me + me.normalize() * Astronaut::BODY_UP);
    push = push.length() > 1e-3f ? push.normalize() : me.normalize();
    bool killed = hit(push);
    Vec2 at = p.center + center - center.normalize() * NearField::WALK_DROP;
    const Charm::Def& d = Charm::def(Charm::SPINES);
    const float col[3] = {d.r, d.g, d.b};
    for (int i = 0; i < 12; i++) {
        float ang = 30.0f * i + 30.0f * fxRand();
        spawnParticle(at, Vec2(cosd(ang), sind(ang)) * (1.6f + 1.6f * fxRand()), 0.3f + 0.15f * fxRand(), 1.7f, col, 0);
    }
    app.hitStop = HIT_STOP;
    if (!killed) return;
    int got = addItem(Trade::CARBON, carbon);
    for (int i = 0; i < got * 2; i++)
        spawnParticle(at, Vec2(fxRand() - 0.5f, fxRand() - 0.5f) * 3.0f, 2.0f, 2.2f, p.look.flora, 1);
    leechKill(at);
    gainXp(xp);
}

// Who the creatures of mine may go after, at the world I am at: me (always
// first), and online the others there on foot. Feet and chest are
// planet-local (theirs as shown here); `under` = down in a hole or a cave,
// `swim` = in the water.
struct Quarry { Vec2 feet, chest; bool onFoot, under, swim; };
static std::vector<Quarry> gQuarry;
static void gatherQuarry(const Planet& p, bool underground, bool swimming) {
    gQuarry.clear();
    Vec2 me = app.astronaut.pos - p.center;
    gQuarry.push_back({me, me + me.normalize() * Astronaut::BODY_UP, app.spacewalking, underground, swimming});
    if (!app.online) return;
    for (const Net::Peer& q : Net::peers) {
        if (!Net::hereOnFoot(q)) continue;
        gQuarry.push_back({q.astro, q.astro + q.astro.normalize() * Astronaut::BODY_UP, true, q.d[26] > 0.5f,
                           p.sea && q.d[27] > 0.4f});
    }
}
// The nearest to `from` of those `ok` lets it hunt; -1 if there are none.
template <class Ok> static int nearestQuarry(Vec2 from, Ok ok) {
    int best = -1;
    float bestD = 0.0f;
    for (int i = 0; i < (int)gQuarry.size(); i++) {
        if (!ok(gQuarry[i])) continue;
        float d = (gQuarry[i].chest - from).length();
        if (best < 0 || d < bestD) { best = i; bestD = d; }
    }
    return best;
}
// The others' creatures (Net::foes) here at the world I am at, still theirs.
template <class Fn> static void eachFoeHere(Fn fn) {
    for (Net::Foe& f : Net::foes)
        if (f.planet == app.dominantIdx && !f.orphan) fn(f);
}

static float roostHash(unsigned int n) {
    n = (n ^ 61u) ^ (n >> 16);
    n *= 9u;
    n ^= n >> 4;
    n *= 0x27d4eb2du;
    n ^= n >> 15;
    return (n & 0xffffffu) * (1.0f / 16777216.0f);
}

// Bats roost beside some of the stalactites of the natural caves: hang one
// at each such roost near someone underground (unless its bat was killed
// lately), and let roosting ones far from anyone go.
static void roostBats(const Planet& p, Vec2 me) {
    double now = app.worldFrames / 60.0;
    for (size_t i = 0; i < app.bats.size();) {
        const Bat& b = app.bats[i];
        if (b.state == Bat::State::Roosting && (b.local - me).length() > BAT_ROOST_RANGE + 200.0f) {
            app.bats[i] = app.bats.back();
            app.bats.pop_back();
        } else {
            i++;
        }
    }
    // Two players down in one cave: a roost has one bat, the lower id's.
    // Mine goes if theirs is there (at once if it still hangs there).
    eachFoeHere([&](Net::Foe& f) {
        if (f.kind != Net::BAT || f.owner > app.netId) return;
        for (size_t i = 0; i < app.bats.size(); i++) {
            Bat& b = app.bats[i];
            if (b.roostId != f.b.roostId) continue;
            if (b.state == Bat::State::Roosting) { app.bats[i] = app.bats.back(); app.bats.pop_back(); }
            else b.leave();
            break;
        }
    });
    if (app.bats.size() >= 6) return;
    float share = std::min(1.0f, 0.34f * gDebug.bats);
    for (int i = 0; i < (int)p.caveProps.size() && app.bats.size() < 6; i++) {
        const Planet::CaveProp& c = p.caveProps[i];
        if (c.kind != Planet::CaveProp::Stalactite || !c.inside) continue;
        if ((c.local - me).length() > BAT_ROOST_RANGE) continue;
        unsigned int h = (unsigned int)i * 2654435761u ^ p.seed;
        if (roostHash(h) >= share) continue;
        bool there = false;
        for (const Bat& b : app.bats) there = there || b.roostId == i;
        eachFoeHere([&](Net::Foe& f) { there = there || (f.kind == Net::BAT && f.b.roostId == i); });
        if (there) continue;
        auto gone = app.batGone.find(app.dominantIdx * 1000000 + i);
        if (gone != app.batGone.end() && gone->second > now) continue;
        // Beside the stalactite, up under the ceiling: from a little below
        // its root, out to one side, rise until the rock is a body away.
        Vec2 grow(cosd(c.dir), sind(c.dir));
        Vec2 side(-grow.y, grow.x);
        if (roostHash(h + 7u) < 0.5f) side = side * -1.0f;
        Vec2 at = c.local + grow * 14.0f + side * 13.0f;
        if (p.rockAt(p.center + at) > -Bat::RADIUS) continue;
        int k = 0;
        while (k < 60 && p.rockAt(p.center + at - grow) < -Bat::RADIUS - 1.0f) { at = at - grow; k++; }
        Bat b;
        b.spawn(at, (unsigned int)(roostHash(h + 13u) * 1e6f) + 1u, i);
        app.bats.push_back(b);
    }
}

// ============================================================================
// Infested worlds (world/infestation.h; docs/gameplay.md, *Infested worlds*).
// (The user, 2026-12-08: "We should create some enemy in the galaxy. Some
// zerg like growth, or robots that take over or both. Maybe when you go to
// planets with green atmospheres that's the enemy and when you detroy the
// last one. The planet returns to blue skys and the villagers thank you."
// Then: "we can call them infested planets." The rest is mine.)
//
// Some worlds with air, never a system's home world, have been taken by a
// growth: a few nests rooted on the ground, and a sky gone green. A nest is
// cut out with the blade, Infestation::HP cuts. It fights back two ways: its
// brood, crawlers that come up out of the ground beside it by day as well as
// by night while someone on foot is near; and its burst, when you stand at
// its heart: it swells and lights up (the tell), then bursts, a hit for
// anyone still close. With each nest gone the sky is a little less green;
// with the last it clears, the world is free, and the first trader you see
// there thanks you with credits. Until then a trader will mark the nearest
// nest for you.
//
// The nests are part of the world, shared like its tunnels: every cut goes
// to the others (Net::NEST) and into the log, and what you know to be gone
// is kept with the system's memory (systemStateText), so a world you freed
// stays free.
// ============================================================================
static constexpr int OP_NEST = 9;                   // Net::NEST (declared further down)
static constexpr int WAY_NEST = 1002;               // a mark's goal: the nearest nest (beside WAY_SHIP and WAY_POST)
static constexpr int XP_NEST = 25, XP_FREED = 100;  // a nest cut out; a world freed
static constexpr int NEST_CARBON = 6;               // what a nest leaves
static constexpr int FREED_CREDITS = 300;           // what a freed world's people give you
static constexpr float NEST_WAKE = 520.0f;          // on foot this near a nest, its brood comes up
static constexpr int NEST_BROOD = 2;                // of its brood out at once (one more once it has been cut)
static constexpr float NEST_BROOD_EVERY = 8.0f;     // seconds between them
static constexpr int NEST_FLIERS = 2;               // of its fliers in the air at once
static constexpr float NEST_FLIER_EVERY = 6.0f;     // seconds before one that was cut down is replaced
static constexpr float NEST_FLIER_UP = 100.0f;      // they circle this far over its heart...
static constexpr float NEST_GUARD = 340.0f;         // ...and come for anyone on foot this near that point
static constexpr float NEST_FLIER_TURN = 2.2f;      // they dive in turn: this long after the other's dive before the next one's tell
static constexpr float NEST_BURST_NEAR = 80.0f;     // this near its heart and it starts to swell...
static constexpr float NEST_TELL = 0.9f;            // ...for this long (the tell)...
static constexpr float NEST_BURST_REACH = 105.0f;   // ...then bursts: a hit for anyone this near
static constexpr float NEST_BURST_EVERY = 3.0f;     // seconds before it can again
static constexpr float CHEER_TIME = 120.0f;         // seconds a freed world's people go on waving
static const float NEST_GLOW[3] = {0.66f, 1.0f, 0.38f};
static unsigned int gInfestTold = 0;    // worlds of this system whose infestation has been announced, a bit each
static unsigned int gInfestToldSeed = 0;
static int gNestHudKey = -2;            // change detector for the HUD's nests readout
static bool gBroodMet = false, gBurstMet = false;   // said once a session

// The brood's tones: the nests' dark plum, on every world.
static void broodTones(float body[3], float shade[3]) {
    static const float FLESH[3] = {0.25f, 0.16f, 0.29f};
    for (int i = 0; i < 3; i++) {
        body[i] = FLESH[i];
        shade[i] = FLESH[i] * 0.6f;
    }
}

// Where a nest's heart is drawn (it stands a little behind the walking line).
static Vec2 nestDrawn(const Planet& p, const Planet::Nest& n) {
    Vec2 h = Infestation::heart(p, n);
    return h - (h - p.center).normalize() * 4.0f;
}

// One of a nest's brood comes up beside it. False if there was nowhere to.
static bool spawnBrood(const Planet& p, int idx) {
    const Planet::Nest& n = p.nests[idx];
    float perDeg = std::max(1.0f, p.baseRadius) * DEG2RAD;
    for (int tries = 0; tries < 5; tries++) {
        float a = n.angle + (fxRand() < 0.5f ? -1.0f : 1.0f) * (70.0f + 120.0f * fxRand()) / perDeg;
        if (p.overWater(a)) continue;
        Vec2 up(cosd(a), sind(a));
        float r = p.surfaceRadius(a) + 30.0f;
        int k = 0;
        while (k < 120 && p.rockAt(p.center + up * r) < -Crawler::FOOT_R) { r -= 2.0f; k++; }
        if (k >= 120) continue;
        Crawler c;
        c.spawn(up * r, (unsigned int)(fxRand() * 1e6f) + 1u, 1.0f + 0.25f * fxRand());
        c.brood = true;
        c.nest = idx;
        app.crawlers.push_back(c);
        crawlerDirt(p, c.local, 8);
        return true;
    }
    return false;
}

// A nest is dead (`mine`: by my cut): it comes apart, its brood dies with
// it, and if it was the world's last, the world is free.
static void nestDied(Planet& p, int idx, bool mine) {
    Planet::Nest& n = p.nests[idx];
    n.tell = -1.0f;
    if (mine && app.online) n.logged = true;
    Vec2 at = nestDrawn(p, n), up = (at - p.center).normalize(), side(-up.y, up.x);
    float flesh[3], shade[3];
    broodTones(flesh, shade);
    for (int i = 0; i < 24; i++)
        spawnParticle(at + side * ((fxRand() - 0.5f) * 40.0f) + up * ((fxRand() - 0.5f) * 40.0f),
                      Vec2(fxRand() - 0.5f, fxRand() - 0.5f) * 1.8f, 1.0f + 0.7f * fxRand(), 7.0f + 6.0f * fxRand(), flesh, 3);
    for (int i = 0; i < 30; i++) {
        float ang = fxRand() * 360.0f;
        spawnParticle(at, Vec2(cosd(ang), sind(ang)) * (1.2f + 3.4f * fxRand()) + up * 1.2f, 0.7f + 0.7f * fxRand(),
                      1.6f + 1.2f * fxRand(), NEST_GLOW, i % 3 ? 2 : 0);
    }
    for (Crawler& c : app.crawlers) {
        if (!c.brood || c.nest != idx) continue;
        for (int k = 0; k < Crawler::HP && c.hittable(); k++) c.hit(up);
        if (c.alive()) c.retreat();
    }
    for (Bat& b : app.bats)
        if (b.brood() && b.nest() == idx && b.hittable()) b.hit(up);
    app.navHudKey = -1;
    gNestHudKey = -2;
    if (mine) {
        int got = addItem(Trade::CARBON, NEST_CARBON);
        for (int i = 0; i < got * 2; i++)
            spawnParticle(at, Vec2(fxRand() - 0.5f, fxRand() - 0.5f) * 3.0f, 2.0f, 2.2f, p.look.flora, 1);
        gainXp(XP_NEST);
    }
    int left = Infestation::alive(p);
    if (left > 0) {
        notice(std::string(mine ? "Nest cut out: " : "A nest has been cut out: ") + std::to_string(left) +
               (left == 1 ? " nest left on this world" : " nests left on this world"));
    } else {
        showEvent(displayName(p) + " is free",
                  "The last nest is gone and the sky is clearing. The people here will want to thank you: go and see a trader.");
        p.cheer = CHEER_TIME;
        if (mine) gainXp(XP_FREED);
    }
    saveGame();
}

// A cut on a nest of the world I am at (`mine`: of my blade, pushing along
// `push`; else one that came from another player). True if it killed it.
static bool cutNest(int idx, Vec2 push, bool mine) {
    Planet& p = dominantPlanet();
    if (idx < 0 || idx >= (int)p.nests.size()) return false;
    Planet::Nest& n = p.nests[idx];
    if (n.hp <= 0) return false;
    n.hp--;
    n.flash = 0.18f;
    if (mine) n.swingHit = app.swingId;
    if (!n.roused) { n.roused = true; n.spawnIn = 0.0f; }       // (cut: its brood comes at once)
    // Sparks off the blade, and the light out of the sac it cut.
    Vec2 at = nestDrawn(p, n), up = (at - p.center).normalize();
    if (push.length() < 0.5f) push = up;
    for (int i = 0; i < 8; i++) {
        Vec2 v = push * (1.0f + 2.0f * fxRand()) + Vec2(fxRand() - 0.5f, fxRand() - 0.5f) * 2.5f;
        spawnParticle(at, v, 0.25f + 0.2f * fxRand(), 1.6f, mine ? app.astronaut.livery.glow : NEST_GLOW, 0);
    }
    for (int i = 0; i < 6; i++)
        spawnParticle(at, Vec2(fxRand() - 0.5f, fxRand() - 0.5f) * 2.6f + up * 1.2f, 0.6f + 0.4f * fxRand(), 2.0f, NEST_GLOW, 2);
    if (mine) Net::op(OP_NEST, app.dominantIdx, idx, n.hp);
    if (n.hp > 0) return false;
    nestDied(p, idx, mine);
    return true;
}

// Joined a shared system: the nests I know to be gone that its log does not.
static void tellNests() {
    if (!app.online) return;
    for (int w = 0; w < (int)app.planets.size(); w++) {
        for (int i = 0; i < (int)app.planets[w].nests.size(); i++) {
            Planet::Nest& n = app.planets[w].nests[i];
            if (n.hp > 0 || n.logged) continue;
            Net::op(OP_NEST, w, i, 0);
            n.logged = true;
        }
    }
}

// What a trader on an infested world has to say of it (for the page): how
// many nests are left, whether they are thanking you this visit and with
// what, and whether the nearest nest is marked.
static std::string infestTalk() {
    const Planet& p = dominantPlanet();
    if (!p.infested || !infestOn()) return "";
    // (...and how far the nearest is along the ground, and which way: -1 the
    // way the HUD's arrow points left.)
    float along = 0.0f;
    Infestation::nearest(p, playerPos(), &along);
    return ",\"inf\":{\"left\":" + std::to_string(Infestation::alive(p)) + ",\"total\":" + std::to_string(p.nests.size()) +
           ",\"thanks\":" + (gThanksPost >= 0 && gThanksPost == app.tradePost ? "1" : "0") + ",\"cr\":" +
           std::to_string(FREED_CREDITS) + ",\"marked\":" + (gWayAsk == WAY_NEST ? "1" : "0") + ",\"near\":" +
           std::to_string((int)std::fabs(along)) + ",\"side\":" + (along < 0.0f ? "-1" : "1") + "}";
}
// The first trader you see on a world once it is free thanks you for it.
static void infestThanks(int post) {
    Planet& p = dominantPlanet();
    if (!p.infested || !infestOn() || p.thanked || Infestation::alive(p) > 0) return;
    p.thanked = true;
    gThanksPost = post;
    addCredits(FREED_CREDITS);
    saveGame();
}
// The page: "Where are the nests?" The trader marks the nearest one, and
// says where it is (the page, from infestTalk). The panel stays up: shut
// at once, all there was to see was a small tag at the edge of the screen
// (the user, 2026-12-09: "it flashes the screen and disapears").
extern "C" EMSCRIPTEN_KEEPALIVE void tradeShowNests() {
    if (!infestedNow(dominantPlanet())) return;
    gWayAsk = WAY_NEST;
    gWayNeed = 0;
    if (app.tradePost >= 0) pushTrade();
    else notice("Marked: the nearest nest");
}

// HUD: the nests left on the world you are at and the nearest of them,
// along the ground (like the trader's row).
static void updateNestHud() {
    const Planet& p = dominantPlanet();
    int left = infestOn() && p.infested ? Infestation::alive(p) : 0;
    bool show = left > 0 && !app.mapMode && !app.titleOpen &&
                (app.spacewalking || app.state != PLAYING || app.lander.altitude < 6000.0f);
    float along = 0.0f;
    int key = -1;
    if (show) {
        int i = Infestation::nearest(p, playerPos(), &along);
        float d = fabsf(along);
        int bucket = d < 1000.0f ? (int)(d / 10.0f) : 100 + (int)(d / 100.0f);
        key = (((app.dominantIdx * 16 + i) * 16 + left) * 4096 + bucket) * 2 + (along > 0.0f ? 1 : 0);
    }
    if (key == gNestHudKey) return;
    gNestHudKey = key;
    EM_ASM({ if (window.setNestHint) window.setNestHint($0, $1, $2, $3); }, along, show ? 1 : 0, left, (int)p.nests.size());
}

static void updateInfested(float dt, bool live) {
    bool on = infestOn();
    for (Planet& w : app.planets) {
        Infestation::update(w, dt, on);
        w.cheer = std::max(0.0f, w.cheer - dt);
    }
    if (app.system.seed != gInfestToldSeed) {
        gInfestToldSeed = app.system.seed;
        gInfestTold = 0;
    }
    Planet& p = dominantPlanet();
    if (!live || !on || !p.infested || Infestation::alive(p) <= 0) return;
    // Coming down into its air the first time: say what this is.
    if (!((gInfestTold >> app.dominantIdx) & 1u)) {
        Vec2 at = playerPos();
        if (dist(at.x, at.y, p.center.x, p.center.y) < p.atmosphereOuterRadius()) {
            gInfestTold |= 1u << app.dominantIdx;
            int left = Infestation::alive(p);
            showEvent(displayName(p) + " is infested",
                      "Its sky has gone green. " + std::to_string(left) + (left == 1 ? " nest is" : " nests are") +
                      " rooted on it: cut them out with the blade and the sky will clear.");
        }
    }
    if (app.hitStop > 0.0f) return;
    Vec2 me = app.astronaut.pos - p.center;
    Vec2 chest = me + me.normalize() * Astronaut::BODY_UP;
    bool sheltered = app.inRoom >= 0;
    for (int i = 0; i < (int)p.nests.size(); i++) {
        Planet::Nest& n = p.nests[i];
        if (n.hp <= 0) continue;
        Vec2 h = Infestation::heart(p, n) - p.center;
        float d = (chest - h).length();
        // Its brood: out while someone on foot is near.
        if (app.spacewalking && d < NEST_WAKE && crawlersLive(p) && app.crawlerPlanet == app.dominantIdx) {
            n.spawnIn -= dt;
            int out = 0;
            for (const Crawler& c : app.crawlers) out += c.brood && c.nest == i && c.alive() ? 1 : 0;
            eachFoeHere([&](Net::Foe& f) {
                if (f.kind == Net::CRAWLER && f.c.brood && f.c.alive() && (f.c.local - h).length() < 600.0f) out++;
            });
            if (n.spawnIn <= 0.0f && out < NEST_BROOD + (n.roused ? 1 : 0)) {
                if (spawnBrood(p, i) && !gBroodMet) {
                    gBroodMet = true;
                    showEvent("The nest wakes",
                              "Its brood guards it, on the ground and in the air, by day as well. Cut the nest itself: "
                              "when it swells and lights up, get back before it bursts.");
                }
                n.spawnIn = NEST_BROOD_EVERY * (0.8f + 0.4f * fxRand()) / std::max(0.2f, gDebug.crawlers);
            }
        } else {
            n.spawnIn = std::max(n.spawnIn, 1.5f);
        }
        // Its fliers: up out of it into the air over it, while someone on
        // foot is near (the user, 2026-12-09: "there should be flying enemies
        // around the nest because it's too easy to bounce on it until you
        // destroy it by slashing down"). Online a nest has one set: the
        // others' count, and each has its own number.
        if (app.spacewalking && d < NEST_WAKE && gDebug.bats > 0.0f && app.crawlerPlanet == app.dominantIdx) {
            n.flyIn -= dt;
            int out = 0;
            unsigned int used = 0;
            auto count = [&](const Bat& b) {
                if (!b.brood() || b.nest() != i || !b.alive()) return;
                out++;
                used |= 1u << ((b.roostId - Bat::NEST_ROOST) & 7);
            };
            for (const Bat& b : app.bats) count(b);
            eachFoeHere([&](Net::Foe& f) { if (f.kind == Net::BAT) count(f.b); });
            if (n.flyIn <= 0.0f && out < NEST_FLIERS) {
                int slot = 0;
                while (slot < 7 && ((used >> slot) & 1u)) slot++;
                Vec2 up = h.normalize();
                Bat b;
                b.rise(h + up * (0.5f * Infestation::radius(n)), h + up * (NEST_FLIER_UP * n.size),
                       (unsigned int)(fxRand() * 1e6f) + 1u, Bat::NEST_ROOST + i * 8 + slot);
                app.bats.push_back(b);
                Vec2 at = nestDrawn(p, n);
                for (int k = 0; k < 8; k++)
                    spawnParticle(at + up * 18.0f, up * (1.2f + 1.4f * fxRand()) + Vec2(fxRand() - 0.5f, fxRand() - 0.5f) * 1.6f,
                                  0.4f + 0.3f * fxRand(), 1.8f, NEST_GLOW, 0);
                n.flyIn = out + 1 < NEST_FLIERS ? 1.5f : NEST_FLIER_EVERY * (0.8f + 0.4f * fxRand()) / std::max(0.2f, gDebug.bats);
            }
        } else {
            n.flyIn = std::max(n.flyIn, 1.0f);
        }
        // Its burst: it swells while you stand at its heart, then goes.
        n.burstIn = std::max(0.0f, n.burstIn - dt);
        if (n.tell >= 0.0f) {
            n.tell += dt / NEST_TELL;
            if (n.tell >= 1.0f) {
                n.tell = -1.0f;
                n.burstIn = NEST_BURST_EVERY;
                Vec2 at = nestDrawn(p, n);
                for (int k = 0; k < 30; k++) {
                    float ang = 12.0f * k + 12.0f * fxRand();
                    spawnParticle(at, Vec2(cosd(ang), sind(ang)) * (2.6f + 1.6f * fxRand()), 0.45f + 0.25f * fxRand(), 2.3f,
                                  NEST_GLOW, 0);
                }
                if (app.spacewalking && d < NEST_BURST_REACH * n.size && app.biteCooldown <= 0.0f && !sheltered) {
                    takeBite(h, biteHits(0));
                    if (!gBurstMet) {
                        gBurstMet = true;
                        notice("The nest burst: when it swells and lights up, get back");
                    }
                }
            }
        } else if (app.spacewalking && d < NEST_BURST_NEAR * n.size && n.burstIn <= 0.0f) {
            n.tell = 0.0f;
        }
    }
}

// Bring them out — crawlers after dark, bats in the caves — move them, and
// let them bite.
// When something last came for you (seconds of world time): the task line
// does not ask you to put the blade away while it might again.
static double gEngagedAt = -1e9;
static void updateEnemies(float dt, float timeScale, bool live) {
    Planet& p = dominantPlanet();
    if (app.crawlerPlanet != app.dominantIdx) {
        app.crawlers.clear();
        app.bats.clear();
        app.serpents.clear();
        app.crawlerPlanet = app.dominantIdx;
        app.crawlerSpawnIn = 2.5f;
    }
    app.biteCooldown = std::max(0.0f, app.biteCooldown - dt);
    app.hurtFlash = std::max(0.0f, app.hurtFlash - dt / 0.6f);
    app.equipHintIn = std::max(0.0f, app.equipHintIn - dt);
    app.pavedNoticeIn = std::max(0.0f, app.pavedNoticeIn - dt);
    app.hotNoticeIn = std::max(0.0f, app.hotNoticeIn - dt);
    if (!live) return;
    // A sword hit has the fight frozen for an instant.
    if (app.hitStop > 0.0f) { app.hitStop -= dt; return; }
    Astronaut& a = app.astronaut;
    Vec2 me = a.pos - p.center;
    Vec2 up = me.normalize();
    Vec2 chest = me + up * Astronaut::BODY_UP;
    bool underground = app.spacewalking && app.inHole > 0.5f;

    // Crawlers come up only while you are out on the surface at night.
    if (app.spacewalking && crawlersLive(p) && !underground) {
        float sun = sunHeight(p, me);
        float toPost = 0.0f;
        bool nearPost = Outposts::nearest(p, a.pos, &toPost) >= 0 && fabsf(toPost) < CRAWLER_POST_CLEAR - 100.0f;
        if (sun < NIGHT_SPAWN && !nearPost) {
            float dark = smoothstepf(NIGHT_SPAWN, -0.6f, sun);
            int cap = (int)lroundf(gDebug.crawlers * (2.0f + 2.0f * dark));
            // (Theirs near me count too: two players together meet as many as one.)
            int alive = 0;
            for (const Crawler& c : app.crawlers) alive += c.alive() ? 1 : 0;
            eachFoeHere([&](Net::Foe& f) {
                if (f.kind == Net::CRAWLER && f.c.alive() && (f.c.local - me).length() < 1200.0f) alive++;
            });
            app.crawlerSpawnIn -= dt;
            if (app.crawlerSpawnIn <= 0.0f && alive < cap) {
                if (spawnCrawler(p, me) && !app.crawlersMet) {
                    app.crawlersMet = true;
                    showEvent("Something is coming up out of the ground",
                              "Night crawlers hunt after dark. Q (or 2) draws your blade; click to cut. "
                              "They won't cross the paving round a trading post.");
                }
                app.crawlerSpawnIn = (5.0f + 4.0f * fxRand()) / std::max(0.2f, gDebug.crawlers) *
                                     (wears(Charm::SOFT_TREAD) ? Charm::TREAD_CRAWLERS : 1.0f);
            }
        } else {
            app.crawlerSpawnIn = std::max(app.crawlerSpawnIn, 2.5f);
        }
    }
    // Bats wait in the caves, whatever the hour.
    if (underground && gDebug.bats > 0.0f && p.archetype != 6) roostBats(p, me);
    // A serpent comes for whoever swims where the water is deep: one at a
    // time, after a while in the water, and not for some minutes after one
    // has been killed.
    // (In the water: in past the waist. Not "chest under": treading water
    // at the surface, the chest is right at it.)
    bool swimming = app.spacewalking && p.sea && a.wet > 0.4f;
    bool theirSerpent = false;
    eachFoeHere([&](Net::Foe& f) {
        if (f.kind == Net::SERPENT && f.s.alive() && (f.s.local - me).length() < 1500.0f) theirSerpent = true;
    });
    if (swimming && gDebug.serpents > 0.0f && app.serpents.empty() && !theirSerpent &&
        app.worldFrames / 60.0 >= app.serpentBackAt) {
        app.serpentIn -= dt;
        if (app.serpentIn <= 0.0f) {
            if (spawnSerpent(p, me) && !app.serpentsMet) {
                app.serpentsMet = true;
                showEvent("Something moves in the deep",
                          "Sea serpents hunt swimmers in deep water. One circles, rears back with its eyes alight, "
                          "then lunges: cut it as it comes, or get out of the water.");
            }
            app.serpentIn = (7.0f + 6.0f * fxRand()) / std::max(0.2f, gDebug.serpents);
        }
    } else if (!swimming) {
        app.serpentIn = std::max(app.serpentIn, 4.0f);
    }

    bool engaged = false;           // something is coming for you
    // Each goes after the nearest player it can (online, that may be another
    // one: their own game takes the bite, so here it only knows it bit).
    gatherQuarry(p, underground, swimming);
    Crawler::Senses s;
    s.toSun = (sunWorldPos() - p.center).normalize();
    s.speed = gDebug.walkSpeed * 0.85f;          // a little slower than you run
    // In a room nothing can bite you, and the crawlers cannot get in (to
    // them its doorways are wall). One that reaches the room you are in
    // goes for it: a pounce that lands on your own room, standing on the
    // surface, tears at it (tearRoom).
    bool sheltered = app.spacewalking && app.inRoom >= 0 && app.inRoom < (int)p.rooms.size();
    Planet::roomsShut = true;
    for (Crawler& c : app.crawlers) {
        Crawler::State before = c.state;
        int who = nearestQuarry(c.bodyCenter(), [](const Quarry& q) { return q.onFoot; });
        s.hunting = who >= 0;
        s.player = who >= 0 ? gQuarry[who].feet : me;
        if (who <= 0 && sheltered && c.state == Crawler::State::Prowling && c.grounded &&
            p.rooms[app.inRoom].holds(c.bodyCenter(), c.radius() + 9.0f)) {
            c.state = Crawler::State::Crouching;
            c.t = 0.0f;
        }
        bool pouncing = c.update(p, s, dt, timeScale);
        if (before != Crawler::State::Burrowing && c.state == Crawler::State::Burrowing) {
            crawlerDirt(p, c.local, 6);
            // The first time one gives up at the edge of a post's paving
            // (while you can see it): say so.
            if (!app.pavingSeen && app.spacewalking && Outposts::onPaving(p, p.center + c.local, 40.0f) &&
                (c.local - me).length() < 600.0f) {
                app.pavingSeen = true;
                notice("The crawler dug back in: they won't cross a trading post's paving");
            }
        }
        if (c.alive() && c.state != Crawler::State::Burrowing && (c.local - me).length() < 380.0f) engaged = true;
        if (who > 0) {
            if (pouncing && (gQuarry[who].chest - c.bodyCenter()).length() <= c.radius() + 11.0f) c.bit();
            continue;
        }
        if (sheltered) {
            // Cement over the module where it lands holds: its claws only
            // reach plating. (Thick, it lands too far off to tear anyway;
            // either way it scrabbles at the cement and gives up.)
            bool held = p.rooms[app.inRoom].holds(c.bodyCenter(), c.radius() + 5.0f + 40.0f) &&      // (a few balls of cement off)
                        (pouncing || !app.cementHeldTold) && cementCovers(p, p.rooms[app.inRoom], c.bodyCenter());
            if (held && !app.cementHeldTold && c.grounded) {
                app.cementHeldTold = true;
                notice("They can't claw through the cement to your module");
            }
            if (held && pouncing) {
                c.bit();
                cementGrit(p, c.bodyCenter(), 5);
                continue;
            }
            if (pouncing && p.rooms[app.inRoom].holds(c.bodyCenter(), c.radius() + 5.0f)) {
                c.bit();
                tearRoom(p, app.inRoom, c.bodyCenter());
                sheltered = app.inRoom >= 0 && app.inRoom < (int)p.rooms.size();    // (it may have come down)
            }
            continue;
        }
        if (!pouncing || !app.spacewalking || app.biteCooldown > 0.0f) continue;
        if ((chest - c.bodyCenter()).length() > c.radius() + 11.0f) continue;
        c.bit();
        takeBite(c.bodyCenter(), biteHits(0));
        if (c.hittable()) spines(p, c.bodyCenter(), CRAWLER_CARBON, XP_CRAWLER, [&](Vec2 push) { return c.hit(push); });
    }
    Planet::roomsShut = false;
    Bat::Senses bs;
    for (Bat& b : app.bats) {
        Bat::State before = b.state;
        // (A nest's flier goes for whoever is on foot near its nest, above
        // ground or not; a cave's bat for whoever is down there.)
        int who = b.brood() ? nearestQuarry(b.local, [&](const Quarry& q) { return q.onFoot && (q.chest - b.roost).length() < NEST_GUARD; })
                            : nearestQuarry(b.local, [](const Quarry& q) { return q.under; });
        bs.hunting = who >= 0;
        bs.player = who >= 0 ? gQuarry[who].chest : chest;
        bs.wake = who == 0 && wears(Charm::SOFT_TREAD) ? Charm::TREAD_WAKE : 1.0f;
        // A nest's fliers take turns: while one of them holds its tell or
        // dives, the others' own dives wait.
        if (b.brood() && b.state == Bat::State::Flying) {
            bool other = false;
            auto strikes = [&](const Bat& o) {
                other = other || (&o != &b && o.brood() && o.nest() == b.nest() &&
                                  (o.state == Bat::State::Windup || o.state == Bat::State::Diving));
            };
            for (const Bat& o : app.bats) strikes(o);
            eachFoeHere([&](Net::Foe& f) { if (f.kind == Net::BAT) strikes(f.b); });
            if (other) b.t = std::min(b.t, b.hoverFor - NEST_FLIER_TURN);
        }
        bool diving = b.update(p, bs, dt, timeScale);
        if (who > 0) {
            if (b.awake() && (b.local - chest).length() < 380.0f) engaged = true;
            if (diving && (gQuarry[who].chest - b.local).length() <= b.radius() + 11.0f) b.bit();
            continue;
        }
        if (before == Bat::State::Roosting && b.state == Bat::State::Waking && !app.batsMet) {
            app.batsMet = true;
            showEvent("Something stirs on the ceiling",
                      "Cave bats wake when you come down into their cave. They hover, their eyes flare, "
                      "then they dive: cut them as they come.");
        }
        if (b.awake() && (!b.brood() || bs.hunting)) engaged = true;
        if (!diving || !app.spacewalking || app.biteCooldown > 0.0f || sheltered) continue;
        if ((chest - b.local).length() > b.radius() + 11.0f) continue;
        b.bit();
        takeBite(b.local, biteHits(1));
        if (b.hittable())
            spines(p, b.local, BAT_CARBON, XP_BAT, [&](Vec2 push) {
                bool killed = b.hit(push);
                if (killed) app.batGone[app.dominantIdx * 1000000 + b.roostId] = app.worldFrames / 60.0 + gDebug.batBack * 60.0;
                return killed;
            });
    }
    Serpent::Senses ss;
    for (Serpent& q : app.serpents) {
        int who = nearestQuarry(q.local, [](const Quarry& w) { return w.swim; });
        ss.hunting = who >= 0;
        ss.player = who >= 0 ? gQuarry[who].chest : chest;
        bool lunging = q.update(p, ss, dt, timeScale);
        if (who > 0) {
            if (q.alive() && swimming && (q.local - chest).length() < 380.0f) engaged = true;
            if (lunging && (gQuarry[who].chest - q.local).length() <= q.radius() + 12.0f) q.bit();
            continue;
        }
        if (q.alive() && swimming && (q.local - chest).length() < 380.0f) engaged = true;
        if (!lunging || !app.spacewalking || app.biteCooldown > 0.0f || sheltered) continue;
        if ((chest - q.local).length() > q.radius() + 12.0f) continue;
        q.bit();
        takeBite(q.local, biteHits(2));
        if (q.hittable())
            spines(p, q.local, SERPENT_CARBON, XP_SERPENT, [&](Vec2 push) {
                bool killed = q.hit(push);
                if (killed) app.serpentBackAt = app.worldFrames / 60.0 + SERPENT_BACK;
                return killed;
            });
    }
    app.serpents.erase(std::remove_if(app.serpents.begin(), app.serpents.end(),
                                      [](const Serpent& q) { return q.gone(); }),
                       app.serpents.end());
    app.crawlers.erase(std::remove_if(app.crawlers.begin(), app.crawlers.end(),
                                      [](const Crawler& c) { return c.gone(); }),
                       app.crawlers.end());
    app.bats.erase(std::remove_if(app.bats.begin(), app.bats.end(), [](const Bat& b) { return b.gone(); }),
                   app.bats.end());

    // Theirs: one in the middle of its attack bites me when what I see of it
    // reaches me (once an attack). Its owner's game knows it bit someone
    // only from where it shows me; the bite is mine to take.
    eachFoeHere([&](Net::Foe& f) {
        bool attack = false, alive = false;
        Vec2 at;
        float reach = 0.0f;
        int share = biteHits(0);
        if (f.kind == Net::CRAWLER) {
            attack = f.c.state == Crawler::State::Leaping;
            alive = f.c.alive() && f.c.state != Crawler::State::Burrowing;
            at = f.c.bodyCenter();
            reach = f.c.radius() + 11.0f;
        } else if (f.kind == Net::BAT) {
            attack = f.b.state == Bat::State::Diving;
            alive = f.b.awake();
            at = f.b.local;
            reach = f.b.radius() + 11.0f;
            share = biteHits(1);
        } else {
            attack = f.s.state == Serpent::State::Lunging;
            alive = f.s.alive() && swimming;
            at = f.s.local;
            reach = f.s.radius() + 12.0f;
            share = biteHits(2);
        }
        if (alive && (at - me).length() < 380.0f) engaged = true;
        if (!attack) { f.bitMe = false; return; }
        if (f.bitMe || !app.spacewalking || app.biteCooldown > 0.0f || sheltered) return;
        if ((chest - at).length() > reach) return;
        f.bitMe = true;
        takeBite(at, share);
        // (Spines on one of theirs: the cut shows here at once and goes to
        // its owner's game, as a cut of the blade does.)
        bool can = f.kind == Net::CRAWLER ? f.c.hittable() : f.kind == Net::BAT ? f.b.hittable() : f.s.hittable();
        if (can && f.placed)
            spines(p, at, f.kind == Net::CRAWLER ? CRAWLER_CARBON : f.kind == Net::BAT ? BAT_CARBON : SERPENT_CARBON,
                   f.kind == Net::CRAWLER ? XP_CRAWLER : f.kind == Net::BAT ? XP_BAT : XP_SERPENT, [&](Vec2 push) {
                       bool killed = false;
                       if (f.kind == Net::CRAWLER) killed = f.c.hit(push);
                       else if (f.kind == Net::BAT) {
                           killed = f.b.hit(push);
                           if (killed) app.batGone[app.dominantIdx * 1000000 + f.b.roostId] = app.worldFrames / 60.0 + gDebug.batBack * 60.0;
                       } else {
                           killed = f.s.hit(push);
                           if (killed) app.serpentBackAt = app.worldFrames / 60.0 + SERPENT_BACK;
                       }
                       f.hold = 0.5f;
                       Net::hitsOut.push_back({f.owner, f.key, push});
                       Net::sendTimer = 0.0f;
                       return killed;
                   });
    });

    if (engaged) gEngagedAt = app.worldFrames / 60.0;
    // The sword is not out and something is coming: say how to draw it.
    if (engaged && app.spacewalking && app.toolMode != TOOL_SWORD && app.equipHintIn <= 0.0f) {
        notice(hasBlade() ? "Something is coming for you: Q (or 2) draws the blade"
                          : "Something is coming for you: get back to your ship");
        app.equipHintIn = 25.0f;
    }
}

static void drawEnemies(float time) {
    if (app.crawlerPlanet != app.dominantIdx) return;
    const Planet& p = dominantPlanet();
    float body[3], shade[3];
    crawlerTones(p, body, shade);
    float brood[3], broodShade[3];
    broodTones(brood, broodShade);
    for (const Crawler& c : app.crawlers)
        c.draw(app.renderer, p, c.brood ? brood : body, c.brood ? broodShade : shade, time);
    // The caves' bats only show to someone down there (from the surface a
    // cave is only its mouth).
    // (A nest's fliers are out in the open, in its colours.)
    for (const Bat& b : app.bats)
        b.draw(app.renderer, p, b.brood() ? brood : body, b.brood() ? broodShade : shade, time, b.brood() ? 1.0f : app.inHole);
    float back[3], dark[3];
    serpentTones(p, back, dark);
    for (const Serpent& q : app.serpents) q.draw(app.renderer, p, back, dark, time);
    // The others' (their owners move them: Net::updateFoes eases these copies).
    for (const Net::Foe& f : Net::foes) {
        if (f.planet != app.dominantIdx || !f.placed) continue;
        if (f.kind == Net::CRAWLER) f.c.draw(app.renderer, p, f.c.brood ? brood : body, f.c.brood ? broodShade : shade, time);
        else if (f.kind == Net::BAT)
            f.b.draw(app.renderer, p, f.b.brood() ? brood : body, f.b.brood() ? broodShade : shade, time, f.b.brood() ? 1.0f : app.inHole);
        else f.s.draw(app.renderer, p, back, dark, time);
    }
}

// Fish (entities/fish.h): drawn on the walking line, where a swimmer is, so
// the water's tint falls on them alike. They keep clear of anyone in the
// water, a ship afloat on it and the serpents; where one breaks the surface
// there is a splash. (Nothing of them is kept: where they are follows from
// the shared clock, so nothing is sent online either.)
static void drawFish(float time, float dt) {
    app.fishSeen = app.fishAir = 0;
    app.fishNear = -1.0f;
    const Planet& p = dominantPlanet();
    float show = surfaceDressing();
    if (!p.sea || gDebug.fish <= 0.0f || app.titleOpen || show <= 0.05f) return;
    Fish::View v;
    v.focus = Vec2(app.view.focusX, app.view.focusY);
    v.reach = 0.5f * sqrtf((float)app.width * app.width + (float)app.height * app.height) / app.view.scale;
    NearField::Frame nf = nearFrame(time);
    v.px = nf.px;
    for (int i = 0; i < 3; i++) v.light[i] = nf.light[i];
    v.clock = app.worldFrames / 60.0;
    v.dt = dt;
    v.amount = gDebug.fish;
    v.alpha = show;

    Fish::Threat fear[24];
    int fears = 0;
    auto keepClearOf = [&](Vec2 local, float reach, Vec2 vel = Vec2(0, 0)) {
        if (fears < 24) fear[fears++] = Fish::Threat{local, reach, vel};
    };
    // (How fast I and the ship are going over the ground, units a second:
    // from where each was a frame ago, whatever is moving it.)
    Vec2 me = app.astronaut.pos - p.center, ship = app.lander.pos - p.center;
    static Vec2 meWas, shipWas;
    static int wasOn = -1;
    auto speedFrom = [&](Vec2 now, Vec2 was) {
        Vec2 vel = wasOn == app.dominantIdx && dt > 1e-4f ? (now - was) * (1.0f / dt) : Vec2(0, 0);
        return vel.length() < 600.0f ? vel : Vec2(0, 0);       // (not a jump from one place to another)
    };
    Vec2 meVel = speedFrom(me, meWas), shipVel = speedFrom(ship, shipWas);
    meWas = me; shipWas = ship; wasOn = app.dominantIdx;
    if (app.spacewalking && app.astronaut.wet > 0.05f)
        keepClearOf(me + me.normalize() * Astronaut::BODY_UP, 62.0f, meVel);
    if (p.overWater(atan2d(ship.y, ship.x)) && ship.length() < p.seaRadius() + 60.0f) keepClearOf(ship, 90.0f, shipVel);
    for (const Net::Peer& q : Net::peers)
        if (Net::hereOnFoot(q) && q.d[27] > 0.05f) keepClearOf(q.astro + q.astro.normalize() * Astronaut::BODY_UP, 62.0f);
    for (const Serpent& s : app.serpents)
        if (!s.gone()) keepClearOf(s.local, 110.0f);
    for (const Net::Foe& f : Net::foes)
        if (f.planet == app.dominantIdx && f.placed && f.kind == Net::SERPENT) keepClearOf(f.s.local, 110.0f);

    static std::vector<Fish::Splash> splashes;
    splashes.clear();
    app.fishSeen = Fish::draw(app.renderer, p, v, fear, fears, &splashes, &app.fishAir, &app.fishNear);
    for (const Fish::Splash& s : splashes) {
        Vec2 at = p.center + s.local, up = s.local.normalize();
        splashDown(p, at, up * 0.5f, s.size * 0.5f);
        spawnRipple(p, at, s.size * 1.3f);
    }
}

// Red at the screen's edges for a moment after a bite.
static void drawHurtFlash() {
    float k = app.hurtFlash;
    if (k <= 0.001f) return;
    Renderer2D& r = app.renderer;
    r.begin(Mat3(), app.width, app.height);
    r.beginScreenSpace();
    auto strip = [&](Vec2 e0, Vec2 e1, Vec2 i1, Vec2 i0, float a) {
        Renderer2D::Color edge{0.75f, 0.06f, 0.04f, a * k}, in{0.75f, 0.06f, 0.04f, 0};
        r.triangleV(e0, edge, e1, edge, i1, in);
        r.triangleV(e0, edge, i1, in, i0, in);
    };
    strip(Vec2(-1, -1), Vec2(1, -1), Vec2(1, -0.70f), Vec2(-1, -0.70f), 0.40f);
    strip(Vec2(-1, 1),  Vec2(1, 1),  Vec2(1, 0.70f),  Vec2(-1, 0.70f),  0.40f);
    strip(Vec2(-1, -1), Vec2(-1, 1), Vec2(-0.78f, 1), Vec2(-0.78f, -1), 0.40f);
    strip(Vec2(1, -1),  Vec2(1, 1),  Vec2(0.78f, 1),  Vec2(0.78f, -1),  0.40f);
    r.endScreenSpace();
    r.end();
}

// ============================================================================
// Chests and charms (docs/gameplay.md). Most natural caves have a chest in
// the lowest room of the cave proper, and the network of rooms under it has
// more: one in the vault at its bottom and in about half of its dead ends
// (Planet::chests, placed by buildCaves). E beside one, or the right mouse
// button, opens it. Each player opens a chest for themselves, once: nothing
// of it is shared. About four in ten hold a charm (the ones in vaults and
// crystal rooms always do, and so does the first chest you ever open); the
// rest hold credits and something to go with them, more the deeper the
// chest stood. A world's chests hold three different charms between them,
// and which three goes by the world, so the others are on other worlds.
// Charms are worn two at a time (Charm, above the App) and changed aboard
// the ship or in a module. What you have opened and found is the page's to
// keep, beside the save (shell.html: charmStore).
// ============================================================================
static constexpr float CHEST_REACH = 62.0f;     // how near its middle you open one from
static constexpr float CHEST_OPEN = 0.4f;       // seconds the lid takes
static constexpr float CHEST_SHOW = 2.6f;       // ...and what was in it hangs over it after
static constexpr float CHARM_CHESTS = 0.4f;     // the share of chests that hold a charm (a vault's or a crystal room's always does)
static constexpr float RARE_DEPTH = 600.0f;     // ...and from this far down one of those can hold a rare one
static constexpr float LEGEND_DEPTH = 1300.0f;  // a vault's chest this far down can hold a legendary one: a gold chest
static const float CHEST_GLOW[3] = {0.78f, 0.68f, 1.00f};   // the light out of one opened: pale violet, like nothing else down there
static const float CHEST_GOLD[3] = {1.00f, 0.80f, 0.42f};   // ...but for the ones that can hold a legendary stone: gold

static unsigned int chestHash(unsigned int n) {
    n = (n ^ 61u) ^ (n >> 16);
    n *= 9u;
    n ^= n >> 4;
    n *= 0x27d4eb2du;
    n ^= n >> 15;
    return n;
}
static float chest01(unsigned int n) { return (chestHash(n) & 0xffffffu) * (1.0f / 16777216.0f); }

static bool chestOpened(int planet, int idx) {
    return std::find(app.chestsOpen.begin(), app.chestsOpen.end(), planet * 1000 + idx) != app.chestsOpen.end();
}
static bool chestBusy(int planet, int idx) {
    return app.chestFx.t >= 0.0f && app.chestFx.planet == planet && app.chestFx.idx == idx;
}

// The charm of one rarity that a world's chests hold: every world has one
// common, one rare and one legendary. The system's seed shuffles each
// rarity's charms, and the worlds take them in turn: so any three worlds in
// a row have every common and rare one between them, and any two both
// legendary ones.
static int worldCharm(int planet, int rarity) {
    int ids[Charm::COUNT], n = 0;
    for (int i = 0; i < Charm::COUNT; i++)
        if (Charm::def(i).rarity == rarity) ids[n++] = i;
    if (n == 0) return -1;
    unsigned int h = chestHash(app.system.seed ^ (0x63686172u + 977u * (unsigned int)rarity));
    for (int i = n - 1; i > 0; i--) {
        h = chestHash(h + (unsigned int)i);
        std::swap(ids[i], ids[h % (unsigned int)(i + 1)]);
    }
    int nth = 0;
    for (int i = 0; i < planet && i < (int)app.planets.size(); i++) nth += app.planets[i].isSun ? 0 : 1;
    return ids[nth % n];
}

// The best a chest can hold: a rarity, or -1 for one with no charm in it.
//   legendary  the chest in the vault at the bottom of a network, when that
//              is LEGEND_DEPTH down. On a world where none is (a small
//              moon's networks run shallower), its deepest vault's; with no
//              vault at all, the one chest that stands deepest
//   rare       the other vaults' chests and the crystal rooms'; and four in
//              ten of the rest, when they stand RARE_DEPTH down
//   common     ...and when they do not
static int chestTier(int planet, int idx) {
    const Planet& p = app.planets[planet];
    const Planet::Chest& c = p.chests[idx];
    auto legendary = [](const Planet::Chest& q) { return q.vault && q.depth >= LEGEND_DEPTH; };
    if (legendary(c)) return Charm::LEGENDARY;
    bool any = false;
    int lowest = 0;
    for (int i = 0; i < (int)p.chests.size(); i++) {
        const Planet::Chest& q = p.chests[i];
        const Planet::Chest& low = p.chests[lowest];
        any = any || legendary(q);
        if ((q.vault && !low.vault) || (q.vault == low.vault && q.depth > low.depth)) lowest = i;
    }
    if (!any && idx == lowest) return Charm::LEGENDARY;
    if (c.deepest || c.vault) return Charm::RARE;
    if (chest01(c.seed) >= CHARM_CHESTS) return -1;
    return c.depth >= RARE_DEPTH ? Charm::RARE : Charm::COMMON;
}
static const float* chestGlow(int planet, int idx) {
    return chestTier(planet, idx) == Charm::LEGENDARY ? CHEST_GOLD : CHEST_GLOW;
}

// What a chest holds, for you, now.
struct Loot { int charm = -1, credits = 0, item = -1, count = 0; };
static Loot chestLoot(int planet, int idx) {
    const Planet& p = app.planets[planet];
    const Planet::Chest& c = p.chests[idx];
    Loot loot;
    // A charm: the rarest this chest can hold of the ones this world has
    // that you do not have yet. (The first chest you ever open has one.)
    int tier = chestTier(planet, idx);
    if (tier < 0 && app.chestsEver == 0) tier = Charm::COMMON;
    for (int t = tier; t >= 0 && loot.charm < 0; t--) {
        int id = worldCharm(planet, t);
        if (id >= 0 && !((app.charmsOwned >> id) & 1u)) loot.charm = id;
    }
    if (loot.charm >= 0) return loot;
    // Otherwise what the locals would pay for, more of it the deeper the
    // chest stood (and more again where a charm would have been, had you not
    // every one it could hold: the more, the rarer), with something to go
    // with it. No gold: that is Collector II's to earn (docs/gameplay.md,
    // the ladder).
    float deep = std::clamp((c.depth - 150.0f) / 1500.0f, 0.0f, 1.0f);
    loot.credits = 5 * (int)lroundf((60.0f + 260.0f * deep + 50.0f * chest01(c.seed + 1u) + 45.0f * (float)(tier + 1)) / 5.0f);
    float r = chest01(c.seed + 2u), n = chest01(c.seed + 3u);
    float more = 1.0f + deep;            // (twice as much of it at the bottom of a network)
    if (r < 0.34f) { loot.item = Items::FLARE; loot.count = (int)lroundf(3.0f * more); }
    else if (r < 0.62f) { loot.item = Trade::crystalOf(p.archetype); loot.count = (int)((4.0f + n * 3.0f) * more); }
    else if (r < 0.84f) { loot.item = Trade::CALCITE; loot.count = (int)((4.0f + n * 4.0f) * more); }
    else { loot.item = Trade::GLOWCAP; loot.count = (int)((3.0f + n * 3.0f) * more); }
    return loot;
}

// ---- Kept by the page (shell.html: charmStore), beside the save ---------------
static void saveCharms() {
    if (app.titleOpen) return;
    std::string open;
    for (size_t i = 0; i < app.chestsOpen.size(); i++) open += (i ? "," : "") + std::to_string(app.chestsOpen[i]);
    EM_ASM({ if (window.charmStore) window.charmStore.save($0 >>> 0, $1 >>> 0, $2, $3, $4, UTF8ToString($5)); },
           app.system.seed, app.charmsOwned, app.charmSlot[0], app.charmSlot[1], app.chestsEver, open.c_str());
}
static void resetCharms() {
    app.charmsOwned = 0;
    for (int s = 0; s < Charm::SLOTS; s++) app.charmSlot[s] = -1;
    app.chestsOpen.clear();
    app.chestsEver = 0;
    app.chestFx = App::ChestFx();
    app.nearChest = -1;
    app.charmsTold.clear();
}
// A game carried on: the charms you have and wear, and the chests you have
// opened in this system. (charmStore.load: owned, the two worn, chests opened
// anywhere, then this system's.)
static void loadCharms() {
    resetCharms();
    int n = EM_ASM_INT({
        var a = window.charmStore ? window.charmStore.load($0 >>> 0) : null;
        window.CHARM_MEM = a;
        return a ? a.length : -1;
    }, app.system.seed);
    if (n < 2 + Charm::SLOTS) return;
    auto at = [](int i) {
        return (int)EM_ASM_DOUBLE({ var a = window.CHARM_MEM; return a && $0 < a.length ? (+a[$0] || 0) : 0; }, i);
    };
    app.charmsOwned = (unsigned int)at(0) & ((1u << Charm::COUNT) - 1u);
    for (int s = 0; s < Charm::SLOTS; s++) {
        int id = at(1 + s);
        bool twice = false;
        for (int k = 0; k < s; k++) twice = twice || app.charmSlot[k] == id;
        app.charmSlot[s] = id >= 0 && id < Charm::COUNT && ((app.charmsOwned >> id) & 1u) && !twice ? id : -1;
    }
    app.chestsEver = std::max(0, at(1 + Charm::SLOTS));
    for (int i = 2 + Charm::SLOTS; i < n; i++) app.chestsOpen.push_back(at(i));
}
// A new game: none.
static void clearCharms() {
    resetCharms();
    EM_ASM({ if (window.charmStore) window.charmStore.clear(); });
}

// Where charms can be changed: aboard the ship, on foot beside it, or in a
// module (anyone's).
static bool charmsChangeable() { return !app.spacewalking || atShip() || app.inRoom >= 0; }

// The page's side of them (window.setCharms): "owned | worn, worn | can they
// be changed here", told when any of it changes.
static void pushCharms() {
    std::string s = std::to_string(app.charmsOwned) + "|";
    for (int k = 0; k < Charm::SLOTS; k++) s += (k ? "," : "") + std::to_string(app.charmSlot[k]);
    s += charmsChangeable() ? "|1" : "|0";
    if (s == app.charmsTold) return;
    app.charmsTold = s;
    EM_ASM({ if (window.setCharms) window.setCharms(UTF8ToString($0)); }, s.c_str());
}

// The bag's charm tiles: put one on (in a free slot) or take it off. Returns
// 1 if that changed what you wear.
extern "C" EMSCRIPTEN_KEEPALIVE int charmToggle(int id) {
    if (id < 0 || id >= Charm::COUNT || !((app.charmsOwned >> id) & 1u)) return 0;
    if (!charmsChangeable()) {
        notice("Galaxy stones are changed aboard your ship or in a module");
        return 0;
    }
    int at = -1, empty = -1;
    for (int s = Charm::SLOTS - 1; s >= 0; s--) {
        if (app.charmSlot[s] == id) at = s;
        if (app.charmSlot[s] < 0) empty = s;
    }
    if (at >= 0) app.charmSlot[at] = -1;
    else if (empty >= 0) app.charmSlot[empty] = id;
    else {
        notice("Both slots are taken: take a stone out first");
        return 0;
    }
    saveCharms();
    return 1;
}

// The lid is up: what was in it is yours.
static void chestGive() {
    App::ChestFx& fx = app.chestFx;
    fx.given = true;
    if (fx.planet < 0 || fx.planet >= (int)app.planets.size()) return;
    const Planet& p = app.planets[fx.planet];
    if (fx.idx < 0 || fx.idx >= (int)p.chests.size()) return;
    const Planet::Chest& c = p.chests[fx.idx];
    Vec2 up(cosd(c.dir), sind(c.dir));
    app.chestsOpen.push_back(fx.planet * 1000 + fx.idx);
    app.chestsEver++;
    const float* glow = chestGlow(fx.planet, fx.idx);
    float col[3] = {glow[0], glow[1], glow[2]};
    int sparks = 22;
    if (fx.charm >= 0) {
        const Charm::Def& d = Charm::def(fx.charm);
        bool first = app.charmsOwned == 0;
        app.charmsOwned |= 1u << fx.charm;
        int slot = -1;
        for (int s = Charm::SLOTS - 1; s >= 0; s--)
            if (app.charmSlot[s] < 0) slot = s;
        if (slot >= 0) app.charmSlot[slot] = fx.charm;
        col[0] = d.r; col[1] = d.g; col[2] = d.b;
        sparks += 14 * d.rarity;
        showEvent(std::string(d.rarity == Charm::LEGENDARY ? "Legendary galaxy stone found: "
                              : d.rarity == Charm::RARE ? "Rare galaxy stone found: " : "Galaxy stone found: ") + d.name,
                  std::string(d.does) +
                      (slot < 0 ? ". Both slots are taken: change stones aboard your ship or in a module (Tab)"
                                : first ? ". It is set in your suit: Tab shows your galaxy stones" : ". It is set in your suit"));
    } else {
        addCredits(fx.credits);
        int got = fx.item >= 0 ? addItem(fx.item, fx.count) : 0;
        std::string what = std::to_string(fx.credits) + " credits";
        if (got > 0) what += " and " + std::to_string(got) + " " + Items::def(fx.item).name;
        notice("The chest held " + what);
    }
    // Its light let out: sparks up out of the box.
    Vec2 at = p.center + c.local + up * (15.0f - NearField::WALK_DROP), side(-up.y, up.x);
    for (int i = 0; i < sparks; i++) {
        Vec2 v = up * (1.2f + 2.6f * fxRand()) + side * ((fxRand() - 0.5f) * 2.6f);
        spawnParticle(at + side * ((fxRand() - 0.5f) * 18.0f), v, 0.5f + 0.5f * fxRand(), 1.5f + 0.8f * fxRand(),
                      i % 3 ? col : glow, 0);
    }
    saveCharms();
    saveGame();
}

// Open a chest of the world you are at (E beside it, or the right button).
static void openChest(int idx) {
    const Planet& p = dominantPlanet();
    if (idx < 0 || idx >= (int)p.chests.size() || chestOpened(app.dominantIdx, idx)) return;
    if (app.chestFx.t >= 0.0f && !app.chestFx.given) return;        // (one lid at a time)
    Loot loot = chestLoot(app.dominantIdx, idx);
    App::ChestFx fx;
    fx.planet = app.dominantIdx;
    fx.idx = idx;
    fx.t = 0.0f;
    fx.charm = loot.charm;
    fx.credits = loot.credits;
    fx.item = loot.item;
    fx.count = loot.count;
    app.chestFx = fx;
    app.nearChest = -1;
}

// Which shut chest is in reach, the lid of one being opened, and the right
// mouse button (kept for this: Input).
static void updateChests(float dt, bool live) {
    bool right = Input::takeRightClick();       // (taken every frame: a click made elsewhere is not saved up)
    App::ChestFx& fx = app.chestFx;
    if (fx.t >= 0.0f) {
        fx.t += dt;
        if (!fx.given && fx.t >= CHEST_OPEN) chestGive();
        if (fx.t > CHEST_OPEN + CHEST_SHOW) fx.t = -1.0f;
    }
    app.nearChest = -1;
    if (!live || !app.spacewalking || app.dominantIdx != app.activeFieldIdx || app.tradePost >= 0) return;
    const Planet& p = dominantPlanet();
    Vec2 me = app.astronaut.pos - p.center;
    Vec2 chest = me + me.normalize() * Astronaut::BODY_UP;
    float best = CHEST_REACH;
    for (int i = 0; i < (int)p.chests.size(); i++) {
        const Planet::Chest& c = p.chests[i];
        Vec2 mid = c.local + Vec2(cosd(c.dir), sind(c.dir)) * 10.0f;
        float d = (mid - chest).length();
        if (d >= best || chestOpened(app.dominantIdx, i) || chestBusy(app.dominantIdx, i)) continue;
        // In the open between you: not through a wall from a tunnel beside it.
        bool blocked = false;
        for (float t = 6.0f; t < d - 6.0f && !blocked; t += 6.0f)
            blocked = p.rockAt(p.center + chest + (mid - chest) * (t / d)) > 1.5f;
        if (blocked) continue;
        best = d;
        app.nearChest = i;
    }
    if (right && app.nearChest >= 0) openChest(app.nearChest);
}

// The chests' light near the view, as lights for the dark and for the cave
// walls (physical positions): the one being opened flares and then dies
// down. One still shut gives no light: you come on it with your lamp or a
// flare (the user, 2026-12-04: "I don't think chests should glow. It's a
// little too obvious.").
struct ChestLight { Vec2 pos; float radius, strength; const float* col; };
static int chestLights(ChestLight* out, int maxCount) {
    if (app.dominantIdx != app.activeFieldIdx) return 0;
    const Planet& p = dominantPlanet();
    Vec2 focus(app.view.focusX, app.view.focusY);
    float reach = 0.5f * sqrtf((float)app.width * app.width + (float)app.height * app.height) / app.view.scale * 1.1f + 260.0f;
    float time = (float)emscripten_get_now() * 0.001f;
    int n = 0;
    for (int i = 0; i < (int)p.chests.size() && n < maxCount; i++) {
        const Planet::Chest& c = p.chests[i];
        Vec2 at = p.center + c.local + Vec2(cosd(c.dir), sind(c.dir)) * 10.0f;
        if ((at - focus).length() > reach) continue;
        if (!chestBusy(app.dominantIdx, i)) continue;
        float u = std::min(1.0f, app.chestFx.t / CHEST_OPEN);
        float left = app.chestFx.given ? std::max(0.0f, 1.0f - (app.chestFx.t - CHEST_OPEN) / CHEST_SHOW) : 1.0f;
        float radius = (96.0f + 150.0f * u) * (0.25f + 0.75f * left) + 7.0f * sinf(time * 1.7f + (float)i);
        float strength = (0.62f + 0.38f * u) * left;
        out[n++] = ChestLight{at, radius, strength, chestGlow(app.dominantIdx, i)};
    }
    return n;
}

// The chests of the world you are at. Behind the walker (front = false): the
// boxes themselves, on the walking line like everything in a cave (drawn
// WALK_DROP below where they stand), and only to someone who is down there.
// Over the walker (front = true): the light out of the one being opened,
// and what it held rising in it. Inside an active world-space batch.
static void drawChests(float time, bool front) {
    if (app.dominantIdx != app.activeFieldIdx) return;
    const Planet& p = dominantPlanet();
    if (p.chests.empty()) return;
    float alpha = smoothstepf(0.15f, 0.85f, app.inHole) * surfaceDressing();
    if (alpha <= 0.01f) return;
    Renderer2D& r = app.renderer;
    using Color = Renderer2D::Color;
    Vec2 focus(app.view.focusX, app.view.focusY);
    float reach = 0.5f * sqrtf((float)app.width * app.width + (float)app.height * app.height) / app.view.scale * 1.1f + 120.0f;
    const float W = 15.0f, TOP = -14.0f;        // half its width, and where the lid sits (-y is up)
    auto halo = [&](float cx, float cy, float rad, float a0, const float* col) {
        Color in{col[0], col[1], col[2], a0}, edge{col[0], col[1], col[2], 0.0f};
        const int SEG = 20;
        for (int k = 0; k < SEG; k++) {
            float a1 = 360.0f * k / SEG, a2 = 360.0f * (k + 1) / SEG;
            r.triangleV(Vec2(cx, cy), in, Vec2(cx + cosd(a1) * rad, cy + sind(a1) * rad), edge,
                        Vec2(cx + cosd(a2) * rad, cy + sind(a2) * rad), edge);
        }
    };
    for (int i = 0; i < (int)p.chests.size(); i++) {
        const Planet::Chest& c = p.chests[i];
        Vec2 up(cosd(c.dir), sind(c.dir));
        Vec2 at = p.center + c.local - up * NearField::WALK_DROP;
        if ((at - focus).length() > reach) continue;
        // Its light: violet, or gold on the ones that can hold a legendary stone.
        bool gold = chestTier(app.dominantIdx, i) == Charm::LEGENDARY;
        const float* G = gold ? CHEST_GOLD : CHEST_GLOW;
        bool busy = chestBusy(app.dominantIdx, i);
        bool opened = !busy && chestOpened(app.dominantIdx, i);
        const App::ChestFx& fx = app.chestFx;
        float u = busy ? std::min(1.0f, fx.t / CHEST_OPEN) : 0.0f;
        float lid = busy ? 1.0f - (1.0f - u) * (1.0f - u) : opened ? 1.0f : 0.0f;
        float since = busy && fx.given ? fx.t - CHEST_OPEN : 0.0f;                  // seconds since the lid came up
        float left = busy && fx.given ? std::max(0.0f, 1.0f - since / CHEST_SHOW) : 1.0f;
        float lit = busy ? left : 0.0f;              // how much light is in it: only while it is being opened
        float pulse = 0.86f + 0.14f * sinf(time * 0.55f + (float)i * 1.9f);

        r.pushMatrix();
        r.translate(at.x, at.y);
        r.rotate(c.dir + 90.0f);                // -Y is up out of the floor, +X along it
        if (front) {
            if (busy) {
                // The light out of the open box: a shaft widening upward...
                r.setBlend(Renderer2D::Blend::Additive);
                float k = (fx.given ? left : u) * alpha;
                Color lo{G[0], G[1], G[2], 0.34f * k}, clear{G[0], G[1], G[2], 0.0f};
                r.triangleV(Vec2(-W + 4.0f, TOP), lo, Vec2(W - 4.0f, TOP), lo, Vec2(W + 12.0f, TOP - 78.0f), clear);
                r.triangleV(Vec2(-W + 4.0f, TOP), lo, Vec2(W + 12.0f, TOP - 78.0f), clear, Vec2(-W - 12.0f, TOP - 78.0f), clear);
                if (fx.given) {
                    // ...and in it what the box held: it rises, hangs there
                    // a moment and fades. A galaxy stone is a round stone in
                    // its own colour; anything else, the mark for credits.
                    float rise = 30.0f * (1.0f - expf(-since * 5.0f));
                    float y = TOP - 8.0f - rise + 1.6f * sinf(time * 0.9f);
                    float show = std::min(1.0f, since / 0.15f) * std::min(1.0f, (CHEST_SHOW - since) / 0.5f) * alpha;
                    if (fx.charm >= 0) {
                        const Charm::Def& d = Charm::def(fx.charm);
                        const float col[3] = {d.r, d.g, d.b};
                        halo(0.0f, y, 26.0f + 7.0f * (float)d.rarity, (0.30f + 0.08f * (float)d.rarity) * show, col);
                        r.setBlend(Renderer2D::Blend::Normal);
                        // A round stone: its rim (the colour of how rare
                        // it is; a common one's is dark), its own colour,
                        // and a mark on it in two tones.
                        const float* rim = Charm::rim(d.rarity);
                        if (d.rarity > Charm::COMMON) {
                            r.fill(rim[0], rim[1], rim[2], show);
                            r.circle(0.0f, y, 9.4f, 24);
                        }
                        r.fill(0.10f, 0.09f, 0.16f, show);
                        r.circle(0.0f, y, 8.2f, 20);
                        r.fill(d.r * 0.55f, d.g * 0.55f, d.b * 0.55f, show);
                        r.circle(0.0f, y, 6.6f, 20);
                        r.fill(d.r * 0.72f, d.g * 0.72f, d.b * 0.72f, show);
                        r.triangle(0.0f, y - 5.0f, -3.6f, y, 0.0f, y + 5.0f);
                        r.fill(d.r, d.g, d.b, show);
                        r.triangle(0.0f, y - 5.0f, 3.6f, y, 0.0f, y + 5.0f);
                    } else {
                        const float teal[3] = {0.30f, 0.86f, 0.80f};
                        halo(0.0f, y, 22.0f, 0.26f * show, teal);
                        r.setBlend(Renderer2D::Blend::Normal);
                        r.fill(0.12f, 0.52f, 0.50f, show);
                        r.triangle(0.0f, y - 7.5f, -5.4f, y, 0.0f, y + 7.5f);
                        r.fill(0.30f, 0.86f, 0.80f, show);
                        r.triangle(0.0f, y - 7.5f, 5.4f, y, 0.0f, y + 7.5f);
                    }
                }
                r.setBlend(Renderer2D::Blend::Normal);
            }
            r.popMatrix();
            continue;
        }

        // One smooth halo round a box with light in it.
        if (lit > 0.01f) {
            r.setBlend(Renderer2D::Blend::Additive);
            halo(0.0f, -10.0f, 44.0f + 30.0f * u, (0.13f + 0.20f * u) * pulse * lit * alpha, G);
            r.setBlend(Renderer2D::Blend::Normal);
        }
        // The box: plate in two flat tones (a shaded and a lit face), dark
        // straps and feet. Not the cave's stone: it was put here.
        // (Brass straps on the gold ones: told apart even once they are open and dark.)
        const float dark[3] = {0.31f, 0.34f, 0.47f}, face[3] = {0.52f, 0.56f, 0.70f};
        const float iron[3] = {0.17f, 0.18f, 0.28f}, brass[3] = {0.46f, 0.34f, 0.15f};
        const float* strap = gold ? brass : iron;
        auto tone = [&](const float* col) { r.fill(col[0], col[1], col[2], alpha); };
        tone(strap);
        r.quad(-12.0f, 0.5f, -6.5f, 0.5f, -6.5f, -2.5f, -12.0f, -2.5f);
        r.quad(6.5f, 0.5f, 12.0f, 0.5f, 12.0f, -2.5f, 6.5f, -2.5f);
        tone(dark);
        r.quad(-W + 1.0f, -2.0f, 0.0f, -2.0f, 0.0f, TOP, -W, TOP);
        tone(face);
        r.quad(0.0f, -2.0f, W - 1.0f, -2.0f, W, TOP, 0.0f, TOP);
        tone(strap);
        r.quad(-W, TOP, -W + 3.2f, TOP, -W + 4.0f, -2.0f, -W + 1.0f, -2.0f);
        r.quad(W - 3.2f, TOP, W, TOP, W - 1.0f, -2.0f, W - 4.0f, -2.0f);
        // Its seam and its lock: a touch of its colour, lit while the light is in it.
        {
            float k = 0.30f + 0.70f * lit * pulse;
            r.fill(G[0] * k + (1.0f - k) * strap[0], G[1] * k + (1.0f - k) * strap[1], G[2] * k + (1.0f - k) * strap[2], alpha);
            r.quad(-W + 4.0f, -8.7f, W - 4.0f, -8.7f, W - 4.0f, -7.5f, -W + 4.0f, -7.5f);
            r.triangle(0.0f, -12.2f, -3.3f, -8.1f, 0.0f, -4.0f);
            r.triangle(0.0f, -12.2f, 3.3f, -8.1f, 0.0f, -4.0f);
        }
        // Open: the dark inside, lit from within while its light lasts.
        if (lid > 0.02f) {
            float k = 0.85f * lit;
            r.fill(0.06f + G[0] * k, 0.05f + G[1] * k, 0.11f + G[2] * k * 0.9f, alpha);
            r.quad(-W + 2.0f, TOP, W - 2.0f, TOP, W - 3.0f, TOP + 2.6f * lid, -W + 3.0f, TOP + 2.6f * lid);
        }
        // The lid: a low dome, hinged at one end and thrown right back.
        r.pushMatrix();
        r.translate(-W, TOP);
        r.rotate(-108.0f * lid);
        {
            Vec2 dome[9];
            for (int v = 0; v < 9; v++) {
                float t = 180.0f - 180.0f * v / 8.0f;
                dome[v] = Vec2(W + cosd(t) * W, -sind(t) * 8.5f);
            }
            tone(dark);
            r.fanPolygon(W, 0.0f, dome, 5, false);
            tone(face);
            r.fanPolygon(W, 0.0f, dome + 4, 5, false);
            tone(strap);
            r.quad(0.0f, 0.0f, 2.0f * W, 0.0f, 2.0f * W - 0.8f, -2.2f, 0.8f, -2.2f);
        }
        r.popMatrix();
        r.popMatrix();
    }
}

// ============================================================================
// The scanner (C): a pulse that shows the ore in the rock round you, through
// the ground, for a few seconds.
// ============================================================================
static constexpr float SCAN_RANGE = 650.0f, SCAN_SHOW = 8.0f, SCAN_RECHARGE = 10.0f;

static void scanPulse() {
    if (!app.spacewalking) return;
    if (app.upgrades[Trade::Scanner] < 1) { notice("No scanner: a trader can build one (moon crystal, glowcap)"); return; }
    if (app.scanCooldown > 0.0f) { notice("The scanner is recharging"); return; }
    Planet& p = dominantPlanet();
    if (app.dominantIdx != app.activeFieldIdx) return;
    static Deposits::ScanHit hits[96];
    int n = Deposits::scan(p, app.astronaut.pos, SCAN_RANGE, hits, 96);
    app.scanMarks.clear();
    int gold = 0;
    for (int k = 0; k < n; k++) {
        app.scanMarks.push_back(App::ScanMark{hits[k].drawn - p.center, (int)hits[k].kind, hits[k].size});
        gold += hits[k].kind == Planet::Ore::Gold;
    }
    app.scanFrom = app.astronaut.pos - p.center;
    app.scanTime = SCAN_SHOW;
    app.scanCooldown = SCAN_RECHARGE;
    notice(n == 0 ? "Scan: no ore in range"
                  : "Scan: " + std::to_string(n) + " clumps of ore" + (gold ? ", " + std::to_string(gold) + " of them gold" : ""));
}

// Inside an active world-space batch.
static void drawScan() {
    if (app.scanTime <= 0.0f || app.scanMarks.empty() && app.scanTime < SCAN_SHOW - 1.2f) return;
    const Planet& p = dominantPlanet();
    Renderer2D& r = app.renderer;
    float age = SCAN_SHOW - app.scanTime;
    const float SWEEP = 1.2f;
    float ring = SCAN_RANGE * std::min(1.0f, age / SWEEP);
    Vec2 from = p.center + app.scanFrom;
    float px = 1.0f / std::max(app.view.scale, 1e-4f);     // one pixel, in world units
    if (age < SWEEP) {
        float a = 0.45f * (1.0f - age / SWEEP);
        r.fill(0.45f, 1.0f, 0.88f, a);
        const int N = 72;
        for (int i = 0; i < N; i++) {
            float a0 = i * 360.0f / N, a1 = (i + 1) * 360.0f / N;
            r.line(from.x + cosd(a0) * ring, from.y + sind(a0) * ring, from.x + cosd(a1) * ring, from.y + sind(a1) * ring,
                   2.0f * px);
        }
    }
    float fade = std::min(1.0f, app.scanTime / 1.5f);
    for (const App::ScanMark& m : app.scanMarks) {
        Vec2 c = p.center + m.local;
        if ((m.local - app.scanFrom).length() > ring) continue;      // the pulse has not reached it yet
        float col[3];
        Deposits::color(p, (Planet::Ore::Kind)m.kind, col);
        float h = std::max(m.size * 0.9f, 6.0f * px);
        float blink = 0.75f + 0.25f * sinf(age * 6.0f + m.local.x * 0.05f);
        Vec2 up = (c - p.center).normalize(), side(-up.y, up.x);
        Vec2 t = c + up * h, b = c - up * h, l = c - side * (h * 0.7f), rr = c + side * (h * 0.7f);
        r.fill(col[0], col[1], col[2], 0.85f * fade * blink);
        r.triangle(t.x, t.y, l.x, l.y, rr.x, rr.y);
        r.triangle(b.x, b.y, l.x, l.y, rr.x, rr.y);
        r.fill(1.0f, 1.0f, 1.0f, 0.5f * fade * blink);
        Vec2 tt = c + up * (h * 0.55f), ll = c - side * (h * 0.3f), r2 = c + side * (h * 0.3f);
        r.triangle(tt.x, tt.y, ll.x, ll.y, r2.x, r2.y);
    }
}

// ============================================================================
// Warp (T): in open space the ship runs ahead along the way it is already
// going. It is not made to go faster: each frame it covers several frames of
// its own coasting flight (4 or 16 at full warp), and when the warp ends it
// is moving, against the worlds round it, as it was when the warp began. The
// worlds keep their own time, so it works online, where a time warp cannot:
// there is one clock for everyone. Steering, air, or coming up on a world
// ends it.
//
// (It replaced the time warp on 2026-11-30. The user's note: "a warp feature
// that can only be used in space, that increase their velocity but then
// reduces it back to what it was before the warp started. Ideally it takes
// them along their current trajectory faster rather than increasing their
// velocity.")
//
// "The way it is going" is the way the player sees it go: against the worlds.
// Everything in a system is swept round the star together (the home world at
// some 60 units a frame, far more than a ship makes against it), and a ship
// run ahead along its true path round the star would leave its own planet
// behind sideways, along the orbit. So the extra steps are taken against a
// frame that stands still among the worlds: in open space, whatever is on a
// circular orbit at that spot (which is every planet, where it is); near a
// world, that world itself (a moon is not on a circle round the star). In that
// frame the star's pull is already spent on keeping the frame on its circle,
// so only the worlds pull the ship. The ship's speed against the frame is what
// is carried through the warp. The worlds do not move while it runs ahead:
// aim for where a world is, not for where it will be.
// ============================================================================
static constexpr float WARP_SHORT = 9.0f;      // seconds of its closing speed a warp stops short of a world
static float autoWarpStop(int idx, float r, float closing, float speed2);   // (with the autopilot)
static bool warpAllowed() {
    if (app.state != PLAYING || !app.lander.active || app.spacewalking || app.jumpTime >= 0.0f) return false;
    // (Not while the autopilot is bringing the ship in, or burning to keep
    // its orbit: a warp is a coast. Once it rests in orbit, warp as you like.)
    if (app.autoBody >= 0 && (!app.autoHold || app.autoBurn)) return false;
    // Out of the air and well above the ground of every world, and clear of
    // the star: and, closing on one, some seconds short of that (WARP_SHORT),
    // so a ship that warps straight at a world is handed back with room to
    // turn and burn, at the speed it would have had there anyway.
    Vec2 at = app.lander.pos;
    for (const Planet& p : app.planets) {
        float clear = p.isSun ? p.baseRadius * 1.3f
                              : std::max(p.atmosphereOuterRadius(),
                                         p.baseRadius + p.noiseIntensity + std::max(3000.0f, p.baseRadius * 0.15f));
        Vec2 to = p.center - at;
        float d = to.length();
        float closing = d > 1.0f ? (app.lander.vel - p.orbitVel).dot(to) / d : 0.0f;
        if (d < clear + std::max(0.0f, closing) * WARP_SHORT * 60.0f) return false;
        // ...and never nearer than the engine could still brake from (a fast
        // ship needs more than those seconds): where the autopilot comes on.
        if (!p.isSun && closing > 0.0f &&
            d < clear + autoWarpStop((int)(&p - &app.planets[0]), d, closing, (app.lander.vel - p.orbitVel).lengthSq()))
            return false;
    }
    return true;
}
// The frame that stands still among the worlds at a point: how fast it moves,
// and how the worlds pull something there against it.
struct WarpFrame { Vec2 vel, pull; };
static WarpFrame warpFrame(Vec2 at) {
    const Lander& l = app.lander;
    const Planet& sun = app.planets[app.sunIdx];
    // What is on a circular orbit round the star here.
    Vec2 r = at - sun.center;
    float d = std::max(1.0f, r.length());
    Vec2 flow = sun.orbitVel + Vec2(-r.y, r.x) * sqrtf(sun.gravity / (d * d * d));
    // The nearest world takes over as its pull comes up to the star's.
    const Planet& w = app.planets[dominantBody(at)];
    float dw = std::max(1.0f, dist(at.x, at.y, w.center.x, w.center.y));
    float gw = w.gravity / (dw * dw), gs = sun.gravity / (d * d);
    float near = smoothstepf(0.35f, 0.65f, gw / (gw + gs));
    WarpFrame f;
    f.vel = flow + (w.orbitVel - flow) * near;
    f.pull = Vec2(0.0f, 0.0f);
    for (const Planet& b : app.planets) {
        if (b.isSun) continue;
        f.pull += l.gravityAt(b, at);
        // (What pulls that world along with the ship is no pull against it:
        // its planet, for a moon.)
        if (&b != &w) f.pull -= l.gravityAt(b, w.center) * near;
    }
    return f;
}
// This frame's share of the warp: the extra steps of the ship's own flight.
// Call after its ordinary step.
static void warpAhead(float timeScale, float dt) {
    Lander& l = app.lander;
    bool clear = warpAllowed();
    bool on = app.warp > 1 && clear;
    // It eases up to speed, and back more quickly.
    float want = on ? (float)app.warp : 1.0f;
    app.warpRate += (want - app.warpRate) * (1.0f - expf(-dt / (want > app.warpRate ? 0.6f : 0.25f)));
    if (!on && app.warpRate < 1.05f) {
        app.warpRate = 1.0f;
        app.warpBank = 0.0f;
        return;
    }
    // (No step is taken anywhere a warp could not be: it only winds down there.)
    if (!clear) {
        app.warpBank = 0.0f;
        return;
    }
    app.warpBank += app.warpRate - 1.0f;
    for (; app.warpBank >= 1.0f; app.warpBank -= 1.0f) {
        WarpFrame f = warpFrame(l.pos);
        Vec2 rel = l.vel - f.vel + f.pull * timeScale;      // its speed against the worlds
        l.pos += rel * timeScale;
        l.vel = rel + warpFrame(l.pos).vel;                 // ...kept, where it has got to
        if (!warpAllowed()) {           // coming up on something: no further
            app.warpBank = 0.0f;
            break;
        }
    }
    app.dominantIdx = dominantBody(l.pos);
}

// ============================================================================
// The star drive and the jump (decision 1).
// ============================================================================
static bool clearOfWorlds() {
    for (const Planet& p : app.planets) {
        if (p.isSun) continue;
        if (dist(app.lander.pos.x, app.lander.pos.y, p.center.x, p.center.y) < p.baseRadius * 3.0f + 4000.0f) return false;
    }
    return true;
}

// What a jump costs (docs/universe.md): the drive is kept, and each jump
// burns fuel and one crystal. You arrive with what is left in the tank, but
// never less than the stock drop-in needs (startFuel), so the first landing
// in a new system is always possible.
static constexpr float JUMP_FUEL = 40.0f;
// The crystal a jump would burn: of the kind you have most of, from the hold
// first (-1 = none). `inHold` says where it is.
static int jumpCrystal(bool& inHold) {
    int best = -1, bestN = 0;
    for (int pass = 0; pass < 2 && best < 0; pass++) {
        const int* a = pass == 0 ? app.hold : app.pack;
        for (int i = 0; i < App::ITEM_COUNT; i++)
            if (Trade::isCrystal(i) && a[i] > bestN) { best = i; bestN = a[i]; inHold = pass == 0; }
    }
    return best;
}

// Why no jump can happen right now, whatever the star ("" = one can). The
// galaxy map shows it under its Jump button (galaxyState).
static std::string jumpNotReady() {
    if (app.upgrades[Trade::StarDrive] < 1) return "No star drive: a trader can build one from every crystal in the system";
    if (app.jumpTime >= 0.0f) return "The drive is already spooling up";
    if (app.state != PLAYING || !app.lander.active || app.spacewalking) return "Take off first";
    if (!clearOfWorlds()) return "Fly clear of every world first";
    if (app.lander.fuel < JUMP_FUEL) return "A jump takes " + std::to_string((int)JUMP_FUEL) + " fuel";
    bool inHold = false;
    if (jumpCrystal(inHold) < 0) return "A jump burns one crystal: you have none";
    return "";
}
// ...and why not to `target` in particular.
static std::string jumpBlocker(unsigned int target) {
    if (app.upgrades[Trade::StarDrive] < 1) return jumpNotReady();
    if (target == app.system.seed) return "You are here";
    float d = Galaxy::distance(app.system.seed, target);
    if (d < 0.0f) return "No star there";
    if (d > Trade::driveRange(app.upgrades[Trade::StarDrive]) + 1e-4f) return "Out of the drive's range";
    return jumpNotReady();
}

// Start the jump to `target` (a seed the galaxy map picked): the drive spools
// up for a moment, then finishJump. Returns false, with a notice, if it can't.
static bool tryJump(unsigned int target) {
    std::string why = jumpBlocker(target);
    if (!why.empty()) { notice(why); return false; }
    app.lander.fuel -= JUMP_FUEL;
    bool inHold = false;
    int c = jumpCrystal(inHold);
    (inHold ? app.hold : app.pack)[c]--;
    app.inventoryDirty = true;
    app.jumpTarget = target;
    app.jumpTime = 0.0f;
    app.warp = 1;
    closeTrade();
    EM_ASM({ if (window.galaxy) window.galaxy.close(); if (window.startJump) window.startJump(); });
    return true;
}

// This system's own state (which worlds are charted and visited, each post's
// stock) for the save's memory of the systems you have been to
// (rememberSystem), in the same layout as the save's block for the current
// system: count, then per body: bits, post count, then per post stock0,
// stock1, met.
static std::string systemStateText() {
    std::string s = "[" + std::to_string(app.planets.size());
    for (const Planet& p : app.planets) {
        s += "," + std::to_string((p.discovered ? 1 : 0) | (p.visited ? 2 : 0) | infestBits(p)) + "," +
             std::to_string(p.outposts.size());
        for (const Planet::Outpost& o : p.outposts)
            s += "," + std::to_string(o.stock[0]) + "," + std::to_string(o.stock[1]) + "," + (o.met ? "1" : "0");
    }
    // ...then what you keep there: your stores and your rooms.
    std::vector<long long> home;
    homeNumbers(home);
    for (long long v : home) s += "," + std::to_string(v);
    return s + "]";
}
// Hand it to the page, which keeps it per seed (shell.html: galaxy.remember).
static void rememberSystem() {
    std::string s = systemStateText();
    int found = 0, total = 0;
    for (const Planet& p : app.planets) if (!p.isSun) { total++; found += p.discovered ? 1 : 0; }
    EM_ASM({ if (window.galaxy) window.galaxy.remember($0 >>> 0, UTF8ToString($1), $2, $3); },
           app.system.seed, s.c_str(), found, total);
}
// Arriving in a system you have been to before: bring back what you charted
// there and what the posts had left (from the page's memory, if it has it).
static void recallSystem() {
    int n = EM_ASM_INT({
        var w = window.galaxy ? window.galaxy.recall($0 >>> 0) : null;
        window.MEM_ARR = w;
        return w && w.length ? (w[0] | 0) : -1;
    }, app.system.seed);
    if (n != (int)app.planets.size()) return;
    auto at = [](int i) {
        return (int)EM_ASM_DOUBLE({ var a = window.MEM_ARR; return a && $0 < a.length ? (+a[$0] || 0) : 0; }, i);
    };
    int i = 1;
    for (Planet& p : app.planets) {
        int bits = at(i++);
        p.discovered = p.discovered || p.isSun || (bits & 1);
        p.visited = p.visited || (bits & 2);
        infestRecall(p, bits);
        int posts = at(i++);
        for (int k = 0; k < posts; k++) {
            int s0 = at(i++), s1 = at(i++), met = at(i++);
            if (k < (int)p.outposts.size()) {
                p.outposts[k].stock[0] = s0;
                p.outposts[k].stock[1] = s1;
                p.outposts[k].met = met != 0;
            }
        }
    }
    // ...and what you kept there: your stores and your rooms (readHome).
    bool more = EM_ASM_INT({ var a = window.MEM_ARR; return a && $0 < a.length ? 1 : 0; }, i) != 0;
    if (more) readHome([](int k) {
        return EM_ASM_DOUBLE({ var a = window.MEM_ARR; return a && $0 < a.length ? (+a[$0] || 0) : 0; }, k);
    }, i);
    app.navHudKey = -1;
}

// The drive has spooled up: the star you picked. Everything you own comes
// with you, the drive too; this system is remembered (rememberSystem), the
// page reloads into the new seed and puts you in orbit round its home world
// (arriveInOrbit). Where
// a star is, and what is there, is the same for everyone (Galaxy), so
// whoever picks the same star arrives in the same system.
static void finishJump() {
    unsigned int next = app.jumpTarget;
    if (Galaxy::distance(app.system.seed, next) < 0.0f) { app.jumpTime = -1.0f; return; }
    rememberSystem();
    app.jumps++;
    app.flags |= App::F_JUMPED;
    app.lastPostPlanet = app.lastPostIdx = -1;
    std::string s = saveText(next, true);
    EM_ASM({
        try {
            localStorage.setItem('visitor:save', UTF8ToString($0));
            sessionStorage.setItem('visitor:continue', '1');
        } catch (e) {}
        var url = new URL(window.location.href);
        url.searchParams.delete('seed');
        window.location.href = url.toString();
    }, s.c_str(), next);
    app.jumpTime = 1e9f;   // nothing more happens here
}

// ---- The galaxy map's side of it (shell.html: window.galaxy) ---------------
// Everything the map needs to know about you, as JSON: where you are (in light
// years on the map), the drive's range, and whether a jump could go now (and if
// not, why: `why` holds for any star in range; the map works out "out of
// range" itself).
extern "C" EMSCRIPTEN_KEEPALIVE const char* galaxyState() {
    static std::string out;
    float px, py, gx, gy;
    Galaxy::starPos(app.system.seed, px, py);
    Galaxy::core(gx, gy);
    int found = 0, total = 0;
    for (const Planet& p : app.planets) if (!p.isSun) { total++; found += p.discovered ? 1 : 0; }
    bool inHold = false;
    int c = jumpCrystal(inHold);
    out = "{\"seed\":" + std::to_string(app.system.seed) +
          ",\"px\":" + std::to_string(px) + ",\"py\":" + std::to_string(py) +
          ",\"coreX\":" + std::to_string(gx) + ",\"coreY\":" + std::to_string(gy) +
          ",\"size\":" + std::to_string(Galaxy::size()) +
          ",\"drive\":" + std::to_string(app.upgrades[Trade::StarDrive]) +
          ",\"range\":" + std::to_string(Trade::driveRange(app.upgrades[Trade::StarDrive])) +
          ",\"fuel\":" + std::to_string((int)app.lander.fuel) + ",\"jumpFuel\":" + std::to_string((int)JUMP_FUEL) +
          ",\"crystal\":" + std::to_string(c) +
          ",\"found\":" + std::to_string(found) + ",\"total\":" + std::to_string(total) +
          ",\"jumps\":" + std::to_string(app.jumps) +
          ",\"jumping\":" + (app.jumpTime >= 0.0f ? "1" : "0") + ",\"why\":\"" + jumpNotReady() + "\"}";
    return out.c_str();
}
// The map's Jump button. 1 = the drive is spooling up.
extern "C" EMSCRIPTEN_KEEPALIVE int galaxyJump(unsigned int seed) { return tryJump(seed) ? 1 : 0; }

// What the map shows of a star without going there: its colour class and how
// many planets and moons (previewSystem), packed in a byte and worked out once
// per star: class | (planets - 4) << 2 | moons << 4.
static unsigned char galaxyMeta(unsigned int seed) {
    static std::vector<unsigned char> cache;
    if (cache.empty()) cache.assign(Galaxy::SEEDS + 1, 255);
    unsigned char& m = cache[seed];
    if (m == 255) {
        SystemPreview v = previewSystem(seed);
        m = (unsigned char)(v.starClass | (std::clamp(v.planets - 4, 0, 3) << 2) | (std::min(v.moons, 7) << 4));
    }
    return m;
}
// The galaxy's table of stars per cell (Galaxy::counts), handed to the page
// once: it paints its picture of the galaxy from it.
extern "C" EMSCRIPTEN_KEEPALIVE void galaxyTable() {
    EM_ASM({
        if (window.galaxy) window.galaxy.table(HEAPU8.slice($0, $0 + $1 * $1), $1, $2);
    }, Galaxy::counts(), Galaxy::cellsAcross(), (double)Galaxy::CELL);
}
// The stars in a part of the map (light years, x0..x1, y0..y1), at most about
// `most` of them: when there are more, only the ones the map shows first
// (Galaxy::rank under a cut-off) — so the view from far out is a sample of
// the real stars, and more of them come out as you close in. Handed to the
// page (galaxy.stars) as five numbers a star: x, y, seed, the packed byte
// above, and its rank as a share of the cut-off (0 = shown first .. 1); with
// the cut-off itself (1 = these are all the stars there are here).
extern "C" EMSCRIPTEN_KEEPALIVE int galaxyQuery(float x0, float y0, float x1, float y1, int most) {
    static std::vector<float> out;
    out.clear();
    int n = Galaxy::cellsAcross();
    int cx0 = std::clamp((int)std::floor(x0 / Galaxy::CELL), 0, n - 1), cx1 = std::clamp((int)std::floor(x1 / Galaxy::CELL), 0, n - 1);
    int cy0 = std::clamp((int)std::floor(y0 / Galaxy::CELL), 0, n - 1), cy1 = std::clamp((int)std::floor(y1 / Galaxy::CELL), 0, n - 1);
    long total = 0;
    for (int cy = cy0; cy <= cy1; cy++)
        for (int cx = cx0; cx <= cx1; cx++) total += Galaxy::cellCount(cx, cy);
    float cut = total > most && total > 0 ? (float)most / (float)total : 1.0f;
    for (int cy = cy0; cy <= cy1; cy++) {
        for (int cx = cx0; cx <= cx1; cx++) {
            int count = Galaxy::cellCount(cx, cy);
            for (int j = 0; j < count; j++) {
                float x, y;
                unsigned int seed = Galaxy::cellStar(cx, cy, j, x, y);
                float rank = cut < 1.0f ? Galaxy::rank(seed) : 0.0f;
                if (rank >= cut) continue;
                if (x < x0 || x > x1 || y < y0 || y > y1) continue;
                out.push_back(x);
                out.push_back(y);
                out.push_back((float)seed);
                out.push_back((float)galaxyMeta(seed));
                out.push_back(cut < 1.0f ? rank / cut : Galaxy::rank(seed));
            }
        }
    }
    int stars = (int)(out.size() / 5);
    EM_ASM({
        if (window.galaxy) window.galaxy.stars(HEAPF32.slice($0 >> 2, ($0 >> 2) + $1 * 5), $1, $2);
    }, out.data(), stars, (double)cut);
    return stars;
}
// One star, in full: "seed,x,y,class,planets,moons,kinds,name" — kinds one
// digit per planet (its archetype) from the star out. No system is built.
extern "C" EMSCRIPTEN_KEEPALIVE const char* galaxyStar(unsigned int seed) {
    static std::string out;
    out.clear();
    if (!Galaxy::valid(seed)) return out.c_str();
    SystemPreview v = previewSystem(seed);
    float px, py;
    Galaxy::starPos(seed, px, py);
    char kinds[8] = {0};
    for (int k = 0; k < v.planets && k < 6; k++) kinds[k] = (char)('0' + v.kinds[k]);
    char buf[160];
    snprintf(buf, sizeof(buf), "%u,%.3f,%.3f,%d,%d,%d,%s,%s", seed, px, py, v.starClass, v.planets, v.moons, kinds, v.starName.c_str());
    out = buf;
    return out.c_str();
}
// The seeds of the stars in a part of the map, as ranges "a-b,c-d" (whole
// cells): what the page asks the Atlas for, to show the names given there.
extern "C" EMSCRIPTEN_KEEPALIVE const char* galaxyRanges(float x0, float y0, float x1, float y1) {
    static std::string out;
    out = Galaxy::seedRanges((int)std::floor(x0 / Galaxy::CELL), (int)std::floor(y0 / Galaxy::CELL),
                             (int)std::floor(x1 / Galaxy::CELL), (int)std::floor(y1 / Galaxy::CELL));
    return out.c_str();
}
// The map is open: the game lets go of every key and the pointer, so nothing
// stays held down behind it (the page keeps new key presses from the game
// while it is up).
extern "C" EMSCRIPTEN_KEEPALIVE void galaxyOpened() { Input::releaseAll(); }
// Dev hook: jump to `seed` now — no drive, range, fuel or crystal needed, no
// spool-up. Module._debugJumpTo(seed)
extern "C" EMSCRIPTEN_KEEPALIVE void debugJumpTo(unsigned int seed) {
    if (Galaxy::distance(app.system.seed, seed) < 0.0f) return;
    app.jumpTarget = seed;
    finishJump();
}

// ---- Naming worlds (docs/universe.md) ----------------------------------------
// Bodies are keyed by their index in the system (0 = the star). A world can be
// named once you have charted it and nobody has named it yet (or you did, and
// may change it); the star once every world in the system is charted. The page
// keeps the names (yours in the save's memory, everyone's in the Atlas online)
// and tells the game with setBodyName.
static bool allCharted() {
    for (const Planet& p : app.planets) if (!p.isSun && !p.discovered) return false;
    return true;
}
static bool nameable(int i) {
    if (i < 0 || i >= (int)app.planets.size()) return false;
    const Planet& p = app.planets[i];
    if (!p.given.empty() && !p.givenMine) return false;
    return p.isSun ? allCharted() : p.discovered;
}
// N, or the banner's "Name it": open the name box for the world on offer, else
// the one you are at, else the star (when it can be named) — whichever has no
// name yet; failing that, rename your own (the one you are at, then the star).
extern "C" EMSCRIPTEN_KEEPALIVE int requestName() {
    if (app.titleOpen || app.jumpTime >= 0.0f) return -1;
    int pick = -1;
    auto fresh = [](int i) { return nameable(i) && app.planets[i].given.empty(); };
    if (app.nameOffer >= 0 && app.playTime < app.nameOfferUntil && fresh(app.nameOffer)) pick = app.nameOffer;
    else if (fresh(app.dominantIdx)) pick = app.dominantIdx;
    else if (fresh(app.sunIdx)) pick = app.sunIdx;
    else if (nameable(app.dominantIdx)) pick = app.dominantIdx;
    else if (nameable(app.sunIdx)) pick = app.sunIdx;
    if (pick < 0) {
        const Planet& d = dominantPlanet();
        if (!d.discovered) notice("Chart this world first: fly close to it");
        else if (!d.given.empty() && !d.givenMine) notice(displayName(d) + " was named by " + (d.givenBy.empty() ? std::string("someone") : d.givenBy));
        else notice("Nothing to name here");
        return -1;
    }
    const Planet& p = app.planets[pick];
    EM_ASM({ if (window.openNameBox) window.openNameBox($0, UTF8ToString($1), UTF8ToString($2), UTF8ToString($3), $4); },
           pick, p.name.c_str(), p.kind.c_str(), p.given.c_str(), p.isSun ? 1 : 0);
    return pick;
}
// The page: body i of this system is called `name` now (by `by`; mine = this
// player gave it). An empty name takes it away.
extern "C" EMSCRIPTEN_KEEPALIVE void setBodyName(int i, const char* name, const char* by, int mine) {
    if (i < 0 || i >= (int)app.planets.size()) return;
    Planet& p = app.planets[i];
    p.given = name ? name : "";
    p.givenBy = by ? by : "";
    p.givenMine = mine != 0 && !p.given.empty();
    if (i == app.sunIdx) app.system.starName = p.given.empty() ? p.name : p.given;
    if (app.nameOffer == i && !p.given.empty()) app.nameOffer = -1;
    app.navHudKey = -1;
}
// Offer a name for body i: the banner says N for a while.
static void offerName(int i) {
    if (!nameable(i)) return;
    app.nameOffer = i;
    app.nameOfferUntil = app.playTime + 20.0f;
    EM_ASM({ if (window.offerName) window.offerName(); });
}

// ============================================================================
// The world map (M on a world). From the user's board (notes.md, High,
// 2026-12-04): "We need some kind of world map that show you what you
// explored so far. e.g. show the caves where the trading posts are and how
// much of the planet is still unexplored to you."
//
// What you have seen of each world's ground is kept, a strip of it at a
// time: whatever has been on your screen from close enough to make it out
// (on foot, parked, or flying in the lower air), in bins of EXPLORE_BIN
// units of ground. The map (the page's, shell.html: worldMap) draws the
// whole world as a ring, what you have seen in its own colours and the rest
// dark, with the trading posts, the cave mouths you have found, your ship,
// your modules and what you lost where you died; under it the ground near
// you, close up. My calls, unconfirmed: M on a world opens it first (M
// again: the system map, then off); the posts are on it from the start, as
// the HUD's trader line already knows them; it does not draw the tunnels
// underground (the user, 2026-12-03, of the deep caves: "We don't really
// need a map or trail"); it is kept in the browser, one record a system.
// ============================================================================
static constexpr float EXPLORE_BIN = 100.0f;     // units of ground a bin
struct Explored {
    std::vector<uint8_t> bins;   // 1 = seen
    int seen = 0;
};
static std::vector<Explored> gExplored;          // one a world of this system
static bool gExploredDirty = false;
static float gExploredSaved = 0.0f;
static bool gWorldMapOpen = false;

static int exploreBins(const Planet& p) {
    return std::max(64, (int)ceilf(360.0f * DEG2RAD * p.baseRadius / EXPLORE_BIN));
}
static Explored& exploredOf(int idx) {
    if ((int)gExplored.size() != (int)app.planets.size()) gExplored.resize(app.planets.size());
    Explored& e = gExplored[idx];
    int n = exploreBins(app.planets[idx]);
    if ((int)e.bins.size() != n) { e.bins.assign(n, 0); e.seen = 0; }
    return e;
}
static int exploreBinAt(const Planet& p, float angleDeg) {
    int n = exploreBins(p);
    float a = std::fmod(angleDeg, 360.0f);
    if (a < 0.0f) a += 360.0f;
    return std::min(n - 1, (int)(a / 360.0f * n));
}
static float exploredShare(int idx) {
    if (idx < 0 || idx >= (int)app.planets.size() || app.planets[idx].isSun) return 0.0f;
    Explored& e = exploredOf(idx);
    return e.bins.empty() ? 0.0f : (float)e.seen / (float)e.bins.size();
}
static void saveExplored() {
    if (!gExploredDirty || gExplored.empty()) return;
    gExploredDirty = false;
    gExploredSaved = app.playTime;
    std::string s = "{";
    bool first = true;
    static const char* HEX = "0123456789abcdef";
    for (int i = 0; i < (int)gExplored.size(); i++) {
        const Explored& e = gExplored[i];
        if (e.seen <= 0) continue;
        s += (first ? "\"" : ",\"") + std::to_string(i) + "\":\"";
        first = false;
        for (size_t b = 0; b < e.bins.size(); b += 4) {
            int v = 0;
            for (int k = 0; k < 4; k++) if (b + k < e.bins.size() && e.bins[b + k]) v |= 1 << k;
            s += HEX[v];
        }
        s += "\"";
    }
    s += "}";
    EM_ASM({ try { localStorage.setItem('visitor:explored:' + ($0 >>> 0), UTF8ToString($1)); } catch (e) {} },
           app.system.seed, s.c_str());
}
static void loadExplored() {
    gExplored.assign(app.planets.size(), Explored());
    for (int i = 0; i < (int)app.planets.size(); i++) {
        if (app.planets[i].isSun) continue;
        Explored& e = exploredOf(i);
        int len = EM_ASM_INT({
            var o = null;
            try { o = JSON.parse(localStorage.getItem('visitor:explored:' + ($0 >>> 0)) || 'null'); } catch (e) {}
            var t = o && typeof o[$1] === 'string' ? o[$1] : String();
            window.EXPLORED_MEM = t;
            return t.length;
        }, app.system.seed, i);
        for (int c = 0; c < len; c++) {
            int v = EM_ASM_INT({ var t = window.EXPLORED_MEM || String(); return parseInt(t.charAt($0), 16) || 0; }, c);
            for (int k = 0; k < 4; k++) {
                size_t b = (size_t)c * 4 + k;
                if (b < e.bins.size() && ((v >> k) & 1) && !e.bins[b]) { e.bins[b] = 1; e.seen++; }
            }
        }
    }
    EM_ASM({ window.EXPLORED_MEM = null; });
    gExploredDirty = false;
}
static void clearExplored() {
    gExplored.assign(app.planets.size(), Explored());
    gExploredDirty = false;
    EM_ASM({
        try {
            for (var i = localStorage.length - 1; i >= 0; i--) {
                var k = localStorage.key(i);
                if (k && k.indexOf('visitor:explored:') === 0) localStorage.removeItem(k);
            }
        } catch (e) {}
    });
}
// Each frame: the ground on the screen, if it is close enough to make out.
static void updateExplored() {
    if (app.titleOpen || app.mapMode || app.jumpTime >= 0.0f) return;
    const Planet& p = dominantPlanet();
    if (p.isSun) return;
    bool close = app.spacewalking || app.state == LANDED ||
                 (app.state == PLAYING && climbRamp() < 0.35f && app.view.scale > 0.18f);
    if (!close) return;
    Explored& e = exploredOf(app.dominantIdx);
    float span = std::min(3000.0f, 0.5f * app.width / std::max(app.view.scale, 1e-4f));
    float center = atan2d(app.view.focusY - p.center.y, app.view.focusX - p.center.x);
    float perDeg = p.baseRadius * DEG2RAD;
    int n = (int)e.bins.size();
    int b0 = exploreBinAt(p, center - span / perDeg), cnt = (int)ceilf(2.0f * span / EXPLORE_BIN) + 1;
    for (int k = 0; k <= cnt && k < n; k++) {
        int b = (b0 + k) % n;
        if (!e.bins[b]) { e.bins[b] = 1; e.seen++; gExploredDirty = true; }
    }
    if (gExploredDirty && app.playTime - gExploredSaved > 15.0f) saveExplored();
}
// Is there a world under you to map: one you are on, parked on, or in the
// air of?
static bool onAWorld() {
    const Planet& p = dominantPlanet();
    if (p.isSun || app.titleOpen) return false;
    return app.spacewalking || app.state != PLAYING || climbRamp() < 1.0f;
}

// The map's numbers for the page: the world's ground all round (WORLD_SAMPLES
// heights, and for each the tone of its ground and whether it has been seen),
// the ground near `nearAngle` close up (NEAR_SAMPLES over NEAR_SPAN units),
// and where everything on the map is. Angles in degrees round the world.
static constexpr int WORLD_SAMPLES = 720, NEAR_SAMPLES = 480;
static constexpr float NEAR_SPAN = 6000.0f;
static std::string worldMapJson(float nearAngle) {
    const int idx = app.dominantIdx;
    const Planet& p = app.planets[idx];
    Explored& e = exploredOf(idx);
    auto seenAt = [&](float a) { return e.bins[exploreBinAt(p, a)] != 0; };
    auto num = [](float v) { char b[32]; snprintf(b, sizeof(b), "%.2f", v); return std::string(b); };
    auto str = [](const std::string& t) {
        std::string o = "\"";
        for (char c : t) { if (c == '"' || c == '\\') o += '\\'; o += c; }
        return o + "\"";
    };
    auto ground = [&](int n, float a0, float step, std::string& heights, std::string& tones, std::string& seen) {
        for (int i = 0; i < n; i++) {
            float a = a0 + step * i;
            float r = p.surfaceRadius(a);
            heights += (i ? "," : "") + num(r - p.baseRadius);
            Vec2 at = p.center + Vec2(cosd(a), sind(a)) * r;
            tones += (char)('0' + p.groundBand(at));
            seen += seenAt(a) ? '1' : '0';
        }
    };
    Vec2 pp = playerPos() - p.center;
    float you = atan2d(pp.y, pp.x);
    Vec2 toSun = (sunWorldPos() - p.center).normalize();
    std::string j = "{\"name\":" + str(displayName(p)) + ",\"kind\":" + str(p.kind) + ",\"r\":" + num(p.baseRadius) +
                    ",\"seen\":" + num(exploredShare(idx)) + ",\"sea\":" + num(p.sea ? p.seaRadius() - p.baseRadius : -1e6f) +
                    ",\"sun\":" + num(atan2d(toSun.y, toSun.x)) + ",\"air\":" + std::to_string(p.atmosphere ? 1 : 0);
    j += ",\"tones\":[";
    for (int k = 0; k < 5; k++)
        j += (k ? ",[" : "[") + num(p.look.tones[k][0]) + "," + num(p.look.tones[k][1]) + "," + num(p.look.tones[k][2]) + "]";
    j += "],\"water\":[" + num(p.look.water[0]) + "," + num(p.look.water[1]) + "," + num(p.look.water[2]) + "]";
    {
        std::string h, t, s;
        ground(WORLD_SAMPLES, 0.0f, 360.0f / WORLD_SAMPLES, h, t, s);
        j += ",\"world\":{\"h\":[" + h + "],\"t\":\"" + t + "\",\"s\":\"" + s + "\"}";
    }
    {
        float span = NEAR_SPAN / (p.baseRadius * DEG2RAD);
        std::string h, t, s;
        ground(NEAR_SAMPLES, nearAngle - span * 0.5f, span / (NEAR_SAMPLES - 1), h, t, s);
        j += ",\"near\":{\"a\":" + num(nearAngle) + ",\"span\":" + num(span) + ",\"units\":" + num(NEAR_SPAN) +
             ",\"h\":[" + h + "],\"t\":\"" + t + "\",\"s\":\"" + s + "\"}";
    }
    // You (and how far under the ground), your ship.
    float below = p.surfaceRadius(you) - pp.length();
    j += ",\"you\":{\"a\":" + num(you) + ",\"below\":" + num(app.spacewalking ? below : 0.0f) + ",\"foot\":" + std::to_string(app.spacewalking ? 1 : 0) + "}";
    if (app.stuckIdx == idx || app.state == PLAYING) {
        Vec2 sl = app.lander.pos - p.center;
        j += ",\"ship\":{\"a\":" + num(atan2d(sl.y, sl.x)) + ",\"state\":" + std::to_string((int)app.state) + "}";
    }
    j += ",\"posts\":[";
    for (int i = 0; i < (int)p.outposts.size(); i++) {
        const Planet::Outpost& o = p.outposts[i];
        j += (i ? ",{" : "{") + std::string("\"a\":") + num(o.angle) + ",\"keeper\":" + str(o.keeper) + ",\"seen\":" +
             std::to_string(seenAt(o.angle) ? 1 : 0) + ",\"shut\":" + std::to_string(o.closed ? 1 : 0) + ",\"met\":" +
             std::to_string(o.met ? 1 : 0) + "}";
    }
    j += "],\"caves\":[";
    bool first = true;
    int found = 0;
    for (const Planet::CaveMouth& m : p.caveMouths) {
        float perDeg = p.baseRadius * DEG2RAD;
        bool seen = seenAt(m.angle) || seenAt(m.angle - m.half / perDeg) || seenAt(m.angle + m.half / perDeg);
        if (!seen) continue;
        found++;
        j += (first ? "" : ",") + num(m.angle);
        first = false;
    }
    j += "],\"found\":" + std::to_string(found);
    j += ",\"rooms\":[";
    first = true;
    for (const Planet::Room& rm : p.rooms) {
        if (!rm.mine) continue;
        j += (first ? "" : ",") + num(atan2d(rm.local.y, rm.local.x));
        first = false;
    }
    {
        // The waypoint's mark, when it is on this world.
        if (gWay.planet == idx && !gWay.world && !gWay.label.empty())
            j += "],\"way\":{\"a\":" + num(atan2d(gWay.local.y, gWay.local.x)) + ",\"label\":" + str(gWay.label) + "}";
        else
            j += "],\"way\":null";
        j += ",\"lost\":[";
    }
    first = true;
    for (const Lost& d : gLost) {
        if (d.planet != idx) continue;
        j += (first ? "" : ",") + num(atan2d(d.local.y, d.local.x));
        first = false;
    }
    j += "]}";
    return j;
}
static void openWorldMap() {
    Vec2 pp = playerPos() - dominantPlanet().center;
    std::string j = worldMapJson(atan2d(pp.y, pp.x));
    gWorldMapOpen = true;
    Input::releaseAll();
    EM_ASM({ if (window.worldMap) window.worldMap.open(UTF8ToString($0)); }, j.c_str());
}
// The page: the map is shut; `toSystem`: and the system map is wanted.
extern "C" EMSCRIPTEN_KEEPALIVE void worldMapClosed(int toSystem) {
    gWorldMapOpen = false;
    Input::releaseAll();
    if (toSystem) app.mapMode = true;
}
// The page's map tabs (window.maps): is there a world to map; open its map
// (1 if it opened); the system map on or off.
extern "C" EMSCRIPTEN_KEEPALIVE int mapCanWorld() { return onAWorld() ? 1 : 0; }
extern "C" EMSCRIPTEN_KEEPALIVE int mapOpenWorld() {
    if (!onAWorld()) return 0;
    openWorldMap();
    return 1;
}
extern "C" EMSCRIPTEN_KEEPALIVE void mapSetSystem(int on) {
    app.mapMode = on != 0;
    Input::releaseAll();
}
// The page: the close-up wanted round another angle (a click on the ring).
extern "C" EMSCRIPTEN_KEEPALIVE void worldMapLook(float angle) {
    if (!gWorldMapOpen) return;
    std::string j = worldMapJson(angle);
    EM_ASM({ if (window.worldMap) window.worldMap.update(UTF8ToString($0)); }, j.c_str());
}

// ============================================================================
// The objective line (decision 14): the next rung of the ladder.
// ============================================================================
static constexpr int FIRST_CARBON = 10;     // the carbon the first job asks for (one good plant, or a few small ones and some grass)
static constexpr int FIRST_FERRITE = 5;     // ...and the ferrite Drill beam I takes (trade.cpp)
static constexpr float DIG_STEP_BITES = 12.0f;   // ...and how much digging with it ends its step (the beam's bites)
// What the step wants found, for the waypoint (see "Waypoints" below): an
// item id (the nearest of it), WAY_SHIP, WAY_POST, or -1 for nothing to point
// at. Set by objective() with the text.
static constexpr int WAY_SHIP = 1000, WAY_POST = 1001, WAY_WORLD = 2000;   // (WAY_WORLD + a world's index: fly there)
static int gObjGoal = -1;
// The short clip shown under the task line for a step (assets/tutorial/<name>.mp4), or "".
static const char* gObjClip = "";
// The step is the blade's, in the dark of a cave (the flare hint waits for it).
static bool gObjBlade = false;
// The step is digging for it: the waypoint goes to the nearest of it still
// buried, not to rocks on the ground (wayResolve).
static bool gObjBuried = false;
// In one of the world's own caves (not down a hole of your own): under the
// ground, and in one of its rooms. (Not merely near a mouth: at the foot
// of a mesa you are under its slope's line, out in the daylight.)
// Once in, you stay in until you are back up out of the ground (so the
// line does not flicker at a room's edge).
static bool inNaturalCave() {
    static bool in = false;
    if (!app.spacewalking || app.inHole < 0.5f || app.inRoom >= 0) return in = false;
    if (in) return true;
    const Planet& p = dominantPlanet();
    Vec2 me = app.astronaut.pos - p.center;
    for (const Planet::CaveRoom& r : p.caveRooms) {
        Vec2 mid = r.local + Vec2(cosd(r.dir), sind(r.dir)) * (0.5f * r.height);
        if ((me - mid).length() < 0.5f * std::max(r.width, r.height) + 120.0f) return in = true;
    }
    return false;
}
// The task line. The first jobs (land, gather carbon, make fuel, walk to the
// post, sell, the first upgrade) are one action a step, each pointing the
// way (the user, 2026-12-05: "We need a more simplified tutorial. Select the
// harvester tool and harvest some carbon - This will show a mini video
// snippet so they understand." and "For the tutorial we need way points. E.g.
// havest carbon shows you where you need to go"). After that, the steps are
// the ladder's, and a trader marks the way to what they need on request.
static std::string objective() {
    gObjGoal = -1;
    gObjClip = "";
    gObjBlade = false;
    gObjBuried = false;
    auto name = [](int id) {
        return std::string(id >= 0 && id < App::ITEM_COUNT ? Items::def(id).name : "?");
    };
    auto to = [](int goal, std::string text, const char* clip = "") {
        gObjGoal = goal;
        gObjClip = clip;
        return text;
    };
    // Out past the last world without a drive: the way back comes first.
    if (app.beyondSystem && app.upgrades[Trade::StarDrive] < 1)
        return "Turn back: there is nothing out here (M shows the system)";
    int moon = homeMoon();
    std::string moonName = moon >= 0 ? displayName(app.planets[moon]) : std::string("the moon");
    const bool pad = Input::sticksUsed();
    const std::string stepOut = pad ? "Press Out to step out of the ship" : "Press E to step out of the ship";
    const std::string takeBeam = pad ? "Tap the beam on the bar at the bottom" : "Press 1 to take the beam";
    // The first steps out of the ship, before anything is gathered: how to
    // get about, one thing at a time (the user, 2026-12-07: "Maybe we can
    // add tutorials for basic movements before harvesting", in place of the
    // on-foot pop-up). Empty once all three are done.
    auto moveStep = [&]() -> std::string {
        if (!(app.flags & App::F_WALKED)) return to(-1, pad ? "Push the left stick left or right to walk" : "Press A or D to walk", "walk");
        if (!(app.flags & App::F_HOPPED)) return to(-1, pad ? "Flick the left stick up to jump" : "Press W to jump", "jump");
        if (!(app.flags & App::F_JETTED))
            return to(-1, pad ? "Jump, and keep the left stick up to fly with your jetpack" : "Hold Space to fly with your jetpack", "jet");
        return std::string();
    };
    // Calcite, from a cave. Into the cave: it is dark, and the blade is the
    // light (the user, 2026-12-05: "It tells you that it's dark in there.
    // Pull out your blade to light the way and defend against enemies.").
    // Then, at the calcite with the blade still out, the beam is what takes
    // it. Else `line`.
    auto calciteStep = [&](const std::string& line) {
        if (inNaturalCave()) {
            if (!(app.flags & App::F_BLADED)) {
                gObjBlade = true;
                return to(Trade::CALCITE, pad ? "It's dark in here. Tap the blade on the bar: it lights the way and fends off enemies"
                                              : "It's dark in here. Press 2 to pull out your blade: it lights the way and fends off enemies",
                          "blade");
            }
            bool near = false;
            if (gWay.goal == Trade::CALCITE && gWay.cave && gWay.planet >= 0 && gWay.planet < (int)app.planets.size()) {
                Vec2 w = app.planets[gWay.planet].center + gWay.local, me = app.astronaut.pos;
                near = dist(w.x, w.y, me.x, me.y) < 160.0f;
            }
            bool calm = app.worldFrames / 60.0 - gEngagedAt > 4.0;   // (nothing has come for you for a while)
            if (app.toolMode != 0 && near && calm)
                return to(Trade::CALCITE, pad ? "Tap the beam on the bar, and aim it at the calcite"
                                              : "Press 1 for the beam, and hold the mouse button on the calcite", "gather");
        }
        return to(Trade::CALCITE, line);
    };
    // A new game: the ship down broken by a trading post, and the locals'
    // price for mending it is the first jobs, one thing to learn at a time
    // (the user, 2026-12-07: "you drop in on the planet and it shows you how
    // to harvest carbon, then you go sell it, and then they tell you how to
    // dig and you go get some ferrite, and then they gift you the sword and
    // you go use it in the cave to get calcite. They then use the calcite to
    // fix your ship."). See "The ship comes down broken".
    if (app.broken > 0 || crashing()) {
        if (crashing()) return std::string();
        if (!(app.flags & App::F_SOLD)) {
            int have = haveItem(Trade::CARBON, true);
            if (have < FIRST_CARBON) {
                if (!app.spacewalking) return to(-1, stepOut);
                std::string mv = moveStep();
                if (!mv.empty()) return mv;
                if (app.toolMode != 0) return to(Trade::CARBON, takeBeam, "gather");
                std::string count = " (" + std::to_string(have) + " of " + std::to_string(FIRST_CARBON) + " carbon)";
                return to(Trade::CARBON, (pad ? "Aim the right stick at a plant and push it over to gather it"
                                              : "Hold the mouse button on a plant to gather it") + count, "gather");
            }
            if (!app.spacewalking) return to(-1, stepOut);
            return to(WAY_POST, app.tradePost >= 0 ? "Sell your carbon to the trader" : "Take your carbon to the trading post and sell it");
        }
        if (app.broken >= 2) {
            int have = haveItem(Trade::FERRITE, true);
            if (have < MEND_FERRITE) {
                if (!app.spacewalking) return to(-1, stepOut);
                gObjBuried = true;
                if (app.toolMode != 0) return to(Trade::FERRITE, takeBeam, "drill");
                std::string count = " (" + std::to_string(have) + " of " + std::to_string(MEND_FERRITE) + " ferrite)";
                return to(Trade::FERRITE, (pad ? "Dig down to ferrite: push the right stick at bare ground. Let the beam cool when it steams"
                                               : "Dig down to ferrite: hold the mouse button on bare ground. Let the beam cool when it steams") + count,
                          "drill");
            }
            return to(WAY_POST, app.tradePost >= 0 ? "On the Upgrades tab: Ship repair, Mend" : "Take the ferrite to the trader to mend your hull");
        }
        int have = haveItem(Trade::CALCITE, true);
        if (have < MEND_CALCITE) {
            if (!app.spacewalking) return to(-1, stepOut);
            return calciteStep("Bring calcite from a cave: the white rock that hangs and stands in them (" + std::to_string(have) + " of " +
                               std::to_string(MEND_CALCITE) + ")");
        }
        return to(WAY_POST, app.tradePost >= 0 ? "On the Upgrades tab: Ship repair, Mend" : "Take the calcite to the trader to mend your engine");
    }
    // Mended: fly it, and bring it down again (the first landing of a game
    // that began with the crash).
    if ((app.flags & App::F_MENDED) && !(app.flags & App::F_LANDED)) {
        if (app.spacewalking) return to(WAY_SHIP, pad ? "Your ship flies again: go back and press Board" : "Your ship flies again: go back and press E to board it");
        if (app.state == LANDED) return to(-1, pad ? "Push the stick up to lift off" : "Hold W to lift off");
        return "Now land again: slow, upright, on level ground";
    }
    // (A ship that a rescue set down is down too: a first landing that went
    // wrong must not leave the line asking for one while you sit parked.)
    if (!(app.flags & App::F_LANDED) && app.state != LANDED && !app.spacewalking)
        return "Land the ship: slow, upright, on level ground";
    // The first job is the one everything else runs on: what grows is carbon,
    // and carbon is fuel and air. (The user, 2026-12-04, watching a first
    // game: "the first task was to sell something at the store but it should
    // probably to collect carbon.") It counts, so each plant taken is seen to
    // be a step. (After the broken start, whose mending filled the tank, it
    // waits until the tank runs low.)
    const bool lowTank = app.lander.fuel < 0.4f * maxFuel();
    if (!(app.flags & App::F_FUELED) && (!(app.flags & App::F_MENDED) || lowTank)) {
        int have = haveItem(Trade::CARBON, true);
        if (have < FIRST_CARBON) {
            if (!app.spacewalking)
                return to(-1, (app.flags & App::F_MENDED) ? (pad ? "Your tank is low. Press Out and gather carbon: the ship makes fuel from it"
                                                                 : "Your tank is low. Press E and gather carbon: the ship makes fuel from it")
                                                           : stepOut);
            std::string mv = moveStep();
            if (!mv.empty()) return mv;
            if (app.toolMode != 0)
                return to(Trade::CARBON, pad ? "Tap the beam on the bar at the bottom" : "Press 1 to take the beam", "gather");
            std::string count = " (" + std::to_string(have) + " of " + std::to_string(FIRST_CARBON) + " carbon)";
            return to(Trade::CARBON, (pad ? "Aim the right stick at a plant and push it over to gather it"
                                          : "Hold the mouse button on a plant to gather it") + count, "gather");
        }
        if (app.spacewalking)
            return to(WAY_SHIP, pad ? "Go back to the ship and press Board: parked, it makes fuel from your carbon"
                                    : "Go back to the ship and press E to board it: parked, it makes fuel from your carbon");
        return to(-1, "The ship is making fuel from your carbon: watch the FUEL gauge fill");
    }
    if (!(app.flags & App::F_POST)) return to(WAY_POST, "Walk to the trading post. It buys rocks and crystals");
    if (!(app.flags & App::F_SOLD)) return to(WAY_POST, "Sell something at the trading post");
    if (app.upgrades[Trade::Cutter] < 1) {
        int have = haveItem(Trade::FERRITE, true);
        if (have < FIRST_FERRITE)
            return to(Trade::FERRITE, "Take ferrite from rocks with the beam, for Drill beam I (" + std::to_string(have) +
                                          " of " + std::to_string(FIRST_FERRITE) + ")");
        return to(WAY_POST, "Build Drill beam I at a trader: the beam digs longer before it overheats");
    }
    // Drill beam I built: how to dig with it (the user, 2026-12-05: "once we
    // buy the drill beam 1 it should show us a little tutorial on how to use
    // it"), then the caves, with the way to calcite in one shown ("That's a
    // cool way to introduce caves to the user").
    if (!(app.flags & App::F_DUG) && !((app.everHeld >> Trade::CALCITE) & 1u)) {
        if (!app.spacewalking) return to(-1, pad ? "Press Out to step out, then dig with the beam" : "Press E to step out, then dig with the beam");
        if (app.toolMode != 0)
            return to(-1, pad ? "Tap the beam on the bar at the bottom" : "Press 1 to take the beam", "drill");
        return to(-1, pad ? "Push the right stick at the ground to dig into it. Let it cool when it steams"
                          : "Hold the mouse button on the ground to dig into it. Let it cool when it steams", "drill");
    }
    if (!((app.everHeld >> Trade::CALCITE) & 1u))
        return calciteStep("Bring back calcite from a cave: the white rock that hangs and stands in them");
    if (app.upgrades[Trade::Seals] < 1) return "Get Seals I at a trader, for worlds without air";
    if (!(app.flags & App::F_MOON)) return "Fly to " + moonName + " and land on it";
    if (!((app.everHeld >> app.sys.moon) & 1u)) return "Mine " + name(app.sys.moon) + " on " + moonName;
    if (app.upgrades[Trade::Laser] < 1) return "Build Collector II from " + name(app.sys.moon) + ": with it the beam takes gold";
    if (!((app.everHeld >> Trade::GOLD) & 1u)) return "Mine gold, deep underground";
    if (!(app.flags & App::F_PLANET)) return "Land on another planet (a bigger tank helps)";
    if (app.upgrades[Trade::StarDrive] < 1) {
        int got = 0;
        for (int k = 0; k < app.sys.kindCount; k++) got += haveItem(app.sys.kinds[k], true) >= 10;
        if (got < app.sys.kindCount)
            return "Gather 10 of every kind of crystal (" + std::to_string(got) + " of " +
                   std::to_string(app.sys.kindCount) + ")";
        return "Build the star drive at a trader";
    }
    return "Fly clear of every world, J for the galaxy map: pick a star";
}

// ============================================================================
// Waypoints: the way to something, as a mark where it is and a tag that
// points to it from the edge of the screen while it is off it. One at a
// time: what the task line's step wants (gObjGoal), unless a trader has
// marked something for you (the user, 2026-12-05: "when you need to collect
// mushrooms it show you where they are in the cave. When a new player comes
// they can get waypoints from the trading post until they're up to speed").
// A goal is resolved a few times a second to the nearest such thing: an item
// to the nearest plant, rock, cave formation, patch of glowcaps, vein or
// clump that gives it on the world you are on (or, where it is not found
// there, the world it is found on); the ship; the nearest trading post.
// ============================================================================
static constexpr float WAY_HERE = 70.0f;    // nearer than this to the ship or a post, you are there: the tag goes (the mark stays)
static constexpr float WAY_HERE_ITEM = 22.0f;   // ...or to a thing to take (the tag says what it is till you are on it)
static int wayGoal() { return gWayAsk >= 0 ? gWayAsk : gObjGoal; }
// The nearest thing on world `p` that gives `item`, from `me` (a world point).
// What a plant or a stone gives counts too: of two near ones, the one that
// gives more.
// Which natural cave a planet-local point is in: the cave of the room it is
// in or by, or -1.
static int caveOf(const Planet& p, Vec2 local) {
    int cave = -1;
    float best = 1e30f;
    for (const Planet::CaveRoom& r : p.caveRooms) {
        Vec2 mid = r.local + Vec2(cosd(r.dir), sind(r.dir)) * (0.5f * r.height);
        float d = (local - mid).length();
        if (d < 0.5f * std::max(r.width, r.height) + 150.0f && d < best) { best = d; cave = r.cave; }
    }
    return cave;
}
// The nearest of an item (more of it in one place counts as nearer). With
// `inCave` a cave's index (you are in it), only what is in that cave, for a
// way that does not lead back out of it; false if it has none.
static bool wayNearest(int item, const Planet& p, Vec2 me, Vec2& at, bool& cave, int inCave = -1) {
    float best = 1e30f;
    auto consider = [&](Vec2 w, int amount, bool under) {
        if (inCave >= 0 && (!under || caveOf(p, w - p.center) != inCave)) return;
        float d = dist(w.x, w.y, me.x, me.y) / (float)std::clamp(amount, 1, 4);
        if (d < best) { best = d; at = w; cave = under; }
    };
    for (const Planet::Harvestable& h : p.harvest) {
        if (!NearField::alive(h)) continue;
        NearField::Yield y = NearField::yield(p, h);
        if (resourceItem(p, y.resource) == item) consider(NearField::center(p, h), y.amount, false);
    }
    for (const Planet::CaveProp& q : p.caveProps) {
        if (!CaveField::alive(q)) continue;
        NearField::Yield y = CaveField::yield(q);
        if (resourceItem(p, y.resource) == item) consider(CaveField::center(p, q), y.amount, q.inside);
    }
    for (const Planet::Ore& o : p.ores) {
        if (o.mined) continue;
        int it = o.kind == Planet::Ore::Ferrite ? Trade::FERRITE : o.kind == Planet::Ore::Gold ? Trade::GOLD : 2 + p.archetype;
        if (it == item) consider(p.center + o.local, 2, true);
    }
    return best < 1e29f;
}
static void wayResolve() {
    WayFix f;
    f.goal = wayGoal();
    if (f.goal < 0 || app.titleOpen) { gWay = f; return; }
    const Planet& p = dominantPlanet();
    const int here = app.dominantIdx;
    const bool onWorld = onAWorld();
    Vec2 me = playerPos();
    auto worldName = [](int idx) {
        const Planet& w = app.planets[idx];
        return w.discovered ? displayName(w) : std::string("an uncharted world");
    };
    if (f.goal == WAY_SHIP) {
        if (app.spacewalking) {
            int at = app.stuckIdx >= 0 && app.stuckIdx < (int)app.planets.size() ? app.stuckIdx : here;
            const Planet& sp = app.planets[at];
            f.planet = at;
            f.local = app.lander.pos - sp.center;
            f.label = "Your ship";
        }
    } else if (f.goal == WAY_POST) {
        if (onWorld && !p.outposts.empty()) {
            float best = 1e30f;
            for (const Planet::Outpost& o : p.outposts) {
                Vec2 g = Outposts::ground(p, o);
                float d = dist(g.x, g.y, me.x, me.y);
                if (d < best) {
                    best = d;
                    f.planet = here;
                    f.local = g - p.center;
                    f.label = o.met ? o.keeper + "'s trading post" : std::string("Trading post");
                    if (o.closed) f.label += " (shut till dawn)";
                }
            }
        }
    } else if (f.goal == WAY_NEST) {
        // The nearest nest left on the infested world you are at (the
        // mark moves on as each is cut out, and goes with the last, or
        // when you leave for another world).
        int i = infestOn() && !p.isSun ? Infestation::nearest(p, me, nullptr) : -1;
        if (i >= 0) {
            int left = Infestation::alive(p);
            f.planet = here;
            f.local = Infestation::ground(p, p.nests[i]) - p.center;
            f.label = left == 1 ? std::string("The last nest") : "Nest (" + std::to_string(left) + " left)";
        } else if (gWayAsk == WAY_NEST) {
            gWayAsk = -1;
        }
    } else if (f.goal >= WAY_WORLD) {
        int idx = f.goal - WAY_WORLD;
        if (idx >= 0 && idx < (int)app.planets.size() && !(idx == here && onWorld)) {
            f.planet = idx;
            f.world = true;
            f.label = worldName(idx);
        }
    } else if (f.goal < App::ITEM_COUNT) {
        std::string what = Items::def(f.goal).name;
        if (!what.empty()) what[0] = (char)toupper((unsigned char)what[0]);
        if (gWayAsk == f.goal && gWayNeed > 0)
            what += " " + std::to_string(std::min(haveItem(f.goal, true), gWayNeed)) + "/" + std::to_string(gWayNeed);
        Vec2 at;
        bool cave = false;
        int b = bodyWith(f.goal);
        // In a cave with some of it: straight to that, never back to the
        // mouth (the user, 2026-12-05: "Once you go in the cave for the glow
        // caps we should turn that way point to the mouth of the cave off").
        int myCave = onWorld && inNaturalCave() ? caveOf(p, me - p.center) : -1;
        bool inThisCave = myCave >= 0 && wayNearest(f.goal, p, me, at, cave, myCave);
        // Digging for it (the task line's ferrite, on the broken start): the
        // nearest clump still in the ground, a shallow one before a deep one
        // (the scanner's sweep, without showing anything).
        bool buried = false;
        if (!inThisCave && gObjBuried && gWayAsk < 0 && onWorld && app.dominantIdx == app.activeFieldIdx) {
            int kind = f.goal == Trade::FERRITE ? Planet::Ore::Ferrite : f.goal == Trade::GOLD ? Planet::Ore::Gold
                     : f.goal == 2 + p.archetype ? Planet::Ore::Crystal : -1;
            // (scan walks the grid row by row, not outward from you: the
            // list must hold every clump in reach, or it fills up with the
            // far rows and the near ones are never looked at.)
            static Deposits::ScanHit hits[600];
            int n = kind >= 0 ? Deposits::scan(p, me, 900.0f, hits, 600) : 0;
            float best = 1e30f;
            for (int k = 0; k < n; k++) {
                if ((int)hits[k].kind != kind) continue;
                Vec2 l = hits[k].drawn - p.center;
                float depth = std::max(0.0f, p.surfaceRadius(atan2d(l.y, l.x)) - l.length());
                float score = dist(hits[k].drawn.x, hits[k].drawn.y, me.x, me.y) + 1.5f * depth;
                if (score < best) { best = score; at = hits[k].drawn; buried = true; }
            }
        }
        if (buried) {
            f.planet = here;
            f.local = at - p.center;
            f.label = what + ": dig down";
        } else if (inThisCave) {
            f.planet = here;
            f.local = at - p.center;
            f.cave = true;
            f.label = what;
        } else if (onWorld && wayNearest(f.goal, p, me, at, cave)) {
            f.planet = here;
            f.local = at - p.center;
            f.cave = cave;
            f.label = what;
            // In a cave: first the way in, the cave's mouth nearest it, until
            // you are underground and nearer to it than the mouth is (in the
            // cave, not down a hole of your own somewhere else).
            if (cave && !p.caveMouths.empty()) {
                float ta = atan2d(f.local.y, f.local.x), best = 1e30f, mouth = ta;
                for (const Planet::CaveMouth& m : p.caveMouths) {
                    float d = std::fabs(std::fmod(m.angle - ta + 900.0f, 360.0f) - 180.0f);
                    if (d < best) { best = d; mouth = m.angle; }
                }
                Vec2 ml = Vec2(cosd(mouth), sind(mouth)) * p.surfaceRadius(mouth), mw = p.center + ml;
                // (In another cave, one without any: always out and over to
                // the mouth, not straight through the rock between.)
                bool inside = myCave < 0 && app.inHole >= 0.5f && dist(me.x, me.y, at.x, at.y) < dist(mw.x, mw.y, at.x, at.y);
                if (!inside) {
                    f.local = ml;
                    f.cave = false;
                    f.label = "Cave: " + what + " inside";
                }
            }
        } else if (b >= 0 && !(b == here && onWorld)) {
            f.planet = b;
            f.world = true;
            f.label = what + " is on " + worldName(b);
        } else {
            f.label = what + (b < 0 && f.goal >= Trade::CRYSTAL0 && f.goal < Trade::CALCITE ? ": not found in this system" : ": none in reach here");
        }
    }
    gWay = f;
}
// The mark's world point (a whole world: its middle), or false if there is none.
static bool wayPoint(Vec2& w) {
    if (gWay.planet < 0 || gWay.planet >= (int)app.planets.size()) return false;
    w = gWay.world ? app.planets[gWay.planet].center : app.planets[gWay.planet].center + gWay.local;
    return true;
}
// A trader's mark is done with once you have what was wanted.
static void wayCheckAsk() {
    if (gWayAsk < 0 || gWayAsk >= App::ITEM_COUNT || gWayNeed <= 0) return;
    if (haveItem(gWayAsk, true) < gWayNeed) return;
    notice("You have the " + std::to_string(gWayNeed) + " " + std::string(Items::def(gWayAsk).name) +
           " you needed: the mark is gone");
    gWayAsk = -1;
    gWayNeed = 0;
    if (app.tradePost >= 0) pushTrade();
}
// The page's tag: where the mark is on the screen (0..1 across and down; off
// it, the tag goes to the edge it is past), how far, and what it is. Told
// when any of that changes.
static void wayHud() {
    static float next = 0.0f;
    if (app.playTime >= next || app.playTime < next - 1.0f) {
        next = app.playTime + 0.25f;
        wayCheckAsk();
        wayResolve();
    }
    Vec2 w;
    bool show = !app.titleOpen && !app.mapMode && !gWorldMapOpen && !gWay.label.empty();
    float far = 0.0f, nx = 0.5f, ny = 0.5f;
    bool have = wayPoint(w);
    if (show && have) {
        Vec2 me = playerPos();
        far = dist(w.x, w.y, me.x, me.y);
        if (gWay.world) far = std::max(0.0f, far - app.planets[gWay.planet].surfaceRadius(0.0f));
        else if (far < (gWay.goal < App::ITEM_COUNT ? WAY_HERE_ITEM : WAY_HERE)) show = false;
        Vec2 sc = worldToScreen(w);
        nx = sc.x / std::max(1.0f, (float)app.width);
        ny = sc.y / std::max(1.0f, (float)app.height);
    }
    static std::string told = "-";
    char key[160];
    int bucket = far < 1000.0f ? (int)(far / 10.0f) : 100 + (int)(far / 100.0f);
    snprintf(key, sizeof(key), "%d|%d|%d|%d|%d|%d", show ? 1 : 0, have ? 1 : 0, (int)lroundf(nx * 800.0f), (int)lroundf(ny * 800.0f),
             bucket, gWay.cave ? 1 : 0);
    std::string k = std::string(key) + gWay.label + (gWayAsk >= 0 ? "|asked" : "");
    if (k == told) return;
    told = k;
    EM_ASM({ if (window.setWay) window.setWay($0, $1, $2, $3, UTF8ToString($4), $5, $6); },
           show ? 1 : 0, have ? 1 : 0, nx, ny, gWay.label.c_str(), far, (gWay.cave ? 1 : 0) | (gWayAsk >= 0 ? 2 : 0));
}
// The mark: a ring on the spot, a light standing over it, and a point
// coming down onto it, in the HUD's mint. Drawn over the dark (a light).
static void drawWay(Renderer2D& r, float time) {
    Vec2 w;
    if (gWay.world || gWay.planet != app.dominantIdx || !wayPoint(w)) return;
    const Planet& p = app.planets[gWay.planet];
    Vec2 up = (w - p.center).normalize(), side(-up.y, up.x);
    float px = 1.0f / std::max(app.view.scale, 1e-4f);
    float k = std::max(1.0f, px * 0.9f);                 // (no smaller than a few pixels, zoomed far out)
    float pulse = 0.5f + 0.5f * sinf(time * 4.0f);
    float bob = sinf(time * 2.6f) * 4.0f * k;
    const float mint[3] = {0.56f, 1.0f, 0.88f};
    using Color = Renderer2D::Color;
    r.setBlend(Renderer2D::Blend::Additive);
    Color base{mint[0], mint[1], mint[2], 0.20f + 0.08f * pulse}, top{mint[0], mint[1], mint[2], 0.0f};
    float sw = 2.0f * k;
    r.triangleV(w + side * sw, base, w - side * sw, base, w + up * (420.0f * k), top);
    r.fill(mint[0], mint[1], mint[2], 0.10f + 0.10f * pulse);
    r.circle(w.x, w.y, (14.0f + 6.0f * pulse) * k, 24);
    r.setBlend(Renderer2D::Blend::Normal);
    // The point: a chevron over the spot, bobbing.
    Vec2 tip = w + up * (24.0f * k + bob), l = tip + up * (14.0f * k) + side * (10.0f * k), rr = tip + up * (14.0f * k) - side * (10.0f * k);
    Vec2 notch = tip + up * (8.0f * k);
    r.fill(0.02f, 0.10f, 0.09f, 0.85f);
    r.triangle(tip.x - up.x * 2.0f * k, tip.y - up.y * 2.0f * k, l.x + side.x * 2.0f * k, l.y + side.y * 2.0f * k,
               rr.x - side.x * 2.0f * k, rr.y - side.y * 2.0f * k);
    r.fill(mint[0], mint[1], mint[2], 1.0f);
    r.triangle(tip.x, tip.y, l.x, l.y, notch.x, notch.y);
    r.triangle(tip.x, tip.y, notch.x, notch.y, rr.x, rr.y);
}
// The page: "Show me where" at a trader (the item, how many are wanted), or
// a press on a mark that is already there takes it away (item < 0, or the
// tag's ×).
extern "C" EMSCRIPTEN_KEEPALIVE void wayAsk(int item, int need) {
    if (item < 0 || item >= App::ITEM_COUNT || item == gWayAsk) {
        gWayAsk = -1;
        gWayNeed = 0;
    } else {
        gWayAsk = item;
        gWayNeed = need;
        wayResolve();
        if (gWay.world) notice(gWay.label + ": fly there, and the mark will lead you to it");
        else if (gWay.planet >= 0) notice("Marked: the nearest " + std::string(Items::def(item).name) + (gWay.cave ? ", in a cave" : ""));
        else notice("None of it is in reach on this world");
    }
    wayResolve();
    if (app.tradePost >= 0) pushTrade();
}
// For a test: what the mark is now, where it is on the screen (0..1), and its angle round the world.
// Module._debugWay() -> window.WAY_NOW.
extern "C" EMSCRIPTEN_KEEPALIVE void debugWay() {
    wayResolve();
    Vec2 w;
    bool have = wayPoint(w);
    Vec2 me = playerPos();
    Vec2 sc = have ? worldToScreen(w) : Vec2(-1.0f, -1.0f);
    char buf[360];
    snprintf(buf, sizeof(buf), "{\"goal\":%d,\"planet\":%d,\"world\":%d,\"cave\":%d,\"dist\":%.0f,\"ask\":%d,\"sx\":%.4f,\"sy\":%.4f,\"a\":%.3f}",
             gWay.goal, gWay.planet, gWay.world ? 1 : 0, gWay.cave ? 1 : 0, have ? dist(w.x, w.y, me.x, me.y) : -1.0f, gWayAsk,
             sc.x / std::max(1.0f, (float)app.width), sc.y / std::max(1.0f, (float)app.height), atan2d(gWay.local.y, gWay.local.x));
    std::string j = buf;
    {   // Which cave you are in (-1: none), and the mark's (for a test).
        const Planet& p = dominantPlanet();
        int mine = inNaturalCave() ? caveOf(p, me - p.center) : -1;
        int its = have && !gWay.world ? caveOf(p, w - p.center) : -1;
        j.pop_back();
        j += ",\"myCave\":" + std::to_string(mine) + ",\"markCave\":" + std::to_string(its) + "}";
    }
    EM_ASM({ window.WAY_NOW = JSON.parse(UTF8ToString($0)); window.WAY_NOW.label = UTF8ToString($1); }, j.c_str(), gWay.label.c_str());
}

// The herd grows back, one cow at a time, out of sight.
static void updateHerd(float dt) {
    app.herdTimer += dt;
    if (app.herdTimer < 40.0f) return;
    app.herdTimer = 0.0f;
    const Planet& home = homePlanet();
    Vec2 pp = playerPos();
    Vec2 herd = home.center + Vec2(cosd(-90.0f), sind(-90.0f)) * home.surfaceRadius(-90.0f);
    if (app.dominantIdx == app.homeIdx && dist(pp.x, pp.y, herd.x, herd.y) < 2500.0f) return;
    for (Cow& cow : app.cows) {
        if (cow.state != Cow::State::Stowed) continue;
        float angle = -90.0f + (fxRand() - 0.5f);
        cow.spawn(home, angle, home.surfaceRadius(angle) + 7.0f);
        return;
    }
}

// ============================================================================
// Multiplayer (server/server.mjs; the page's window.net does the WebSocket).
//
// The seed builds the same system on every client, so only two things
// travel: where each player is (to the players at the same world, 10 times
// a second), and every change to the world, in the order the server got it
// (so a late joiner replays the log and sees everyone's tunnels). The orbits
// run from the server's clock (Planet::advanceTo), so everyone has the same
// sky. Each player's progress stays their own; nothing collides.
//
// Positions on the wire are relative to the world the player is at: worlds
// move tens of units a frame along their orbits.
// ============================================================================
static void slideDust(const Astronaut& a, Vec2 vel, float timeScale);   // (defined with the astronaut's step)

namespace Net {

// (ROOM and ROOM_GONE carry more than the others: see sendRoom / netRoom.)
enum Op { DIG = 1, HARVEST = 2, CAVE = 3, ORE_GONE = 4, STOCK = 5, ROOM = 6, ROOM_GONE = 7, FILL = 8, NEST = 9 };
static_assert(NEST == OP_NEST, "the nests' op");

float incoming[STATE];
struct PendingCave { int planet, idx; float age; double at; };
std::vector<PendingCave> pendingCave;     // cave formations mined before that world's caves were built here

void op(int kind, double a, double b, double c, double d, double e) {
    if (!app.online) return;
    EM_ASM({ if (window.net) window.net.op($0, $1, $2, $3, $4, $5); }, kind, a, b, c, d, e);
}

void ops(const double* v, int n) {
    if (!app.online || n < 1 || n > 15) return;
    EM_ASM({
        if (!window.net || !window.net.ops) return;
        var list = [];
        for (var i = 0; i < $1; i++) list.push(HEAPF64[($0 >> 3) + i]);
        window.net.ops(list);
    }, v, n);
}

int planetIndex(const Planet& p) { return (int)(&p - &app.planets[0]); }

// Every bite anyone here digs (Planet::digHook) goes to the others...
void digHook(const Planet& p, Vec2 local, float radius) {
    op(DIG, planetIndex(p), roundf(local.x * 100.0f) / 100.0f, roundf(local.y * 100.0f) / 100.0f, radius);
}
// ...and every ball of dirt anyone builds (Planet::fillHook). (The server
// keeps any kind of op and plays them to whoever joins.)
void fillHook(const Planet& p, Vec2 local, float radius) {
    op(FILL, planetIndex(p), roundf(local.x * 100.0f) / 100.0f, roundf(local.y * 100.0f) / 100.0f, radius);
}

// 10 times a second: where I am, as the layout below. (Peers ease and
// extrapolate between states; the hosted server's free allowance counts
// every message, so this is the main cost of playing online.)
void sendState(float dt) {
    if (!app.online || app.titleOpen) return;
    sendTimer -= dt;
    if (sendTimer > 0.0f) return;
    sendTimer = 1.0f / 10.0f;
    static float s[STATE];
    const Planet& p = dominantPlanet();
    Vec2 sl = app.lander.pos - p.center, sv = app.lander.vel - p.orbitVel;
    const Astronaut& a = app.astronaut;
    Vec2 al = a.pos - p.center, av = a.vel, aim = a.aimWorld - p.center, le = app.laserEnd - p.center;
    float v[STATE] = {
        (float)(app.state == PLAYING ? 0 : (app.state == LANDED ? 1 : (gShipBlown ? 3 : 2))),   // 0 ship: flying / landed / wreck / blown up
        sl.x, sl.y, sv.x, sv.y, app.lander.rotation, app.lander.thrustLevel,     // 1-6
        (float)(app.spacewalking ? 1 : 0), al.x, al.y, av.x, av.y,             // 7-11 on foot
        (float)a.facing, a.walkAnim, a.stride, a.air, a.aim, aim.x, aim.y,      // 12-18 the pose
        (float)(a.jetting ? 1 : 0), a.swimPose, a.swimAnim, a.swimGo,          // 19-22
        (float)(app.laserOn ? (app.laserCutting ? 2 : 1) : 0), le.x, le.y,     // 23-25 the hand tool
        app.inHole, a.wet,                                                     // 26-27 underground, in the water
        (float)(a.swordOut ? 1 : 0), (float)(app.swingId % 1000), a.swing,     // 28-30 the blade: out, which swing, how far
        (float)a.swingDir, a.swingAng, a.swordAng, a.swordPoint,               // 31-34
        (float)(a.faceAim ? 1 : 0),                                            // 35
        a.slidePose,                                                           // 36 how far into the slide's pose (0 = not sliding)
    };
    // What the others do not use is sent as 0, so a player standing still
    // sends the same state (and the page can skip it): the parked ship's
    // velocity, the astronaut while aboard (they snap to the new place when
    // they step out: over 200 away), the tool's end while it is off.
    if (v[0] >= 1.0f) v[3] = v[4] = 0.0f;
    if (v[7] < 0.5f) for (int i = 8; i <= 22; i++) v[i] = 0.0f;
    if (v[23] < 0.5f) v[24] = v[25] = 0.0f;
    if (v[7] < 0.5f) { v[26] = v[27] = 0.0f; v[28] = 0.0f; }
    if (v[28] < 0.5f) { v[30] = -1.0f; v[31] = v[32] = v[33] = v[34] = v[35] = 0.0f; }
    // ...and the counters that tick on while they stand still: the run cycle
    // (only drawn with some stride), the swim cycle (only in the water), the
    // aim point (only when aiming).
    if (v[14] <= 0.001f) v[13] = 0.0f;
    if (v[20] <= 0.001f) v[21] = 0.0f;
    if (v[16] <= 0.001f) v[17] = v[18] = 0.0f;
    for (int i = 0; i < STATE; i++) s[i] = v[i];
    // My creatures here, if anyone else is at this world to see them (FOE
    // numbers each, see Foe), and my cuts on theirs.
    static float e[MAX_FOES * FOE];
    static float h[4 * 16];
    int ne = 0, nh = 0;
    bool watched = false;
    for (const Peer& q : peers) watched = watched || q.planet == app.dominantIdx;
    if (watched && app.crawlerPlanet == app.dominantIdx) {
        auto put = [&](int kind, int& id, int state, float t, Vec2 at, Vec2 vel, int facing, float more, float flash,
                       int hp, unsigned int seed) {
            if (ne + FOE > MAX_FOES * FOE) return;
            if (id <= 0) id = ++foeSerial;
            float r[FOE] = {(float)(id * 4 + kind), (float)state, t, at.x, at.y, vel.x, vel.y, (float)facing, more,
                            flash, (float)hp, (float)(seed % 1000000u)};
            for (int i = 0; i < FOE; i++) e[ne++] = r[i];
        };
        for (Crawler& c : app.crawlers)
            put(CRAWLER, c.netId, (int)c.state, c.t, c.local, c.vel, c.facing, c.scale + (c.brood ? BROOD_MARK : 0.0f),
                c.flash, c.hp, c.seed);     // (an infested world's brood: marked in its size)
        for (Bat& b : app.bats)
            put(BAT, b.netId, (int)b.state, b.t, b.local, b.vel, b.facing, (float)b.roostId, b.flash, b.hp, b.seed);
        for (Serpent& q : app.serpents)
            put(SERPENT, q.netId, (int)q.state, q.t, q.local, q.vel, 1, q.turn, q.flash, q.hp, q.seed);
    }
    for (const Hit& x : hitsOut) {
        if (nh + 4 > 4 * 16) break;
        h[nh++] = (float)x.owner; h[nh++] = (float)x.key; h[nh++] = x.push.x; h[nh++] = x.push.y;
    }
    hitsOut.clear();
    EM_ASM({
        if (!window.net) return;
        var a = new Array($2);
        var e = new Array($4);
        var h = new Array($6);
        for (var i = 0; i < $2; i++) a[i] = HEAPF32[($1 >> 2) + i];
        for (var j = 0; j < $4; j++) e[j] = HEAPF32[($3 >> 2) + j];
        for (var k = 0; k < $6; k++) h[k] = HEAPF32[($5 >> 2) + k];
        window.net.sendState($0, a, e, h);
    }, app.dominantIdx, s, STATE, e, ne, h, nh);
}

// A creature of another player's, as their game last told it: its numbers
// (FOE of them, see Foe) into the copy shown here. While a cut of mine on it
// is fresh (`hold`), what I made of the cut stands over what they say: their
// game has not had it yet.
void foeRecord(Foe& f, const float* r) {
    Vec2 at(r[3], r[4]), vel(r[5], r[6]);
    int state = (int)r[1];
    float t = r[2];
    int facing = r[7] < 0.0f ? -1 : 1;
    unsigned int seed = (unsigned int)std::max(1.0f, r[11]);
    bool fresh = !f.placed;
    if (f.kind == CRAWLER) {
        bool brood = r[8] > BROOD_MARK * 0.5f;
        float size = brood ? r[8] - BROOD_MARK : r[8];
        if (fresh) f.c.spawn(at, seed, size);
        if (f.hold <= 0.0f || fresh) {
            f.c.state = (Crawler::State)std::clamp(state, 0, (int)Crawler::State::Gone);
            f.c.t = t; f.c.flash = r[9]; f.c.hp = (int)r[10];
        }
        f.c.facing = facing; f.c.scale = size; f.c.seed = seed; f.c.brood = brood;
    } else if (f.kind == BAT) {
        if (fresh) f.b.spawn(at, seed, (int)r[8]);
        int before = (int)f.b.state;
        if (f.hold <= 0.0f || fresh) {
            f.b.state = (Bat::State)std::clamp(state, 0, (int)Bat::State::Gone);
            f.b.t = t; f.b.flash = r[9]; f.b.hp = (int)r[10];
        }
        // Killed (by them, or another): its roost stays empty here too.
        if (f.b.state == Bat::State::Dying && before != (int)Bat::State::Dying && !fresh)
            app.batGone[f.planet * 1000000 + (int)r[8]] = app.worldFrames / 60.0 + gDebug.batBack * 60.0;
        f.b.facing = facing; f.b.roostId = (int)r[8]; f.b.seed = seed;
    } else {
        if (fresh) f.s.spawn(at, seed);
        int before = (int)f.s.state;
        if (f.hold <= 0.0f || fresh) {
            f.s.state = (Serpent::State)std::clamp(state, 0, (int)Serpent::State::Gone);
            f.s.t = t; f.s.flash = r[9]; f.s.hp = (int)r[10];
        }
        // ...and a serpent killed near me keeps the next one away from me too.
        if (f.s.state == Serpent::State::Dying && before != (int)Serpent::State::Dying && !fresh &&
            f.planet == app.dominantIdx && (at - (app.astronaut.pos - dominantPlanet().center)).length() < 1500.0f)
            app.serpentBackAt = app.worldFrames / 60.0 + SERPENT_BACK;
        f.s.turn = r[8]; f.s.seed = seed;
    }
    f.at = at;
    f.vel = vel;
    f.seen = nowSec();
}

// What a player's state brought of their creatures (n numbers, in foeIn):
// update the copies, start new ones, and those no longer in the list are
// shown going (into the ground, off into the dark or the deep) and dropped.
void takeFoes(int owner, int planet, int n) {
    for (Foe& f : foes) if (f.owner == owner) f.fresh = false;
    for (int i = 0; i + FOE <= n && i < MAX_FOES * FOE; i += FOE) {
        const float* r = foeIn + i;
        int key = (int)r[0], kind = key & 3;
        if (kind > SERPENT) continue;
        Foe* f = nullptr;
        for (Foe& g : foes) if (g.owner == owner && g.key == key && g.planet == planet && !g.orphan) f = &g;
        if (!f) {
            foes.push_back(Foe());
            f = &foes.back();
            f->owner = owner;
            f->key = key;
            f->kind = kind;
            f->planet = planet;
        }
        foeRecord(*f, r);
        f->placed = true;
        f->fresh = true;
    }
    for (Foe& f : foes) {
        if (f.owner != owner || f.fresh || f.orphan) continue;
        f.orphan = true;
        if (f.kind == CRAWLER && f.c.state != Crawler::State::Dying && f.c.state != Crawler::State::Burrowing) f.c.retreat();
        if (f.kind == BAT) f.b.leave();
        if (f.kind == SERPENT) f.s.leave();
    }
}

// Every frame, the copies of their creatures: eased toward where their
// owners said they were, carried on by their velocity since (with a step
// left over from a jump of more than that: snapped), clocks and gaits run on
// here between the states; those that have gone, dropped.
void updateFoes(float dt, float timeScale) {
    double now = nowSec();
    for (size_t i = 0; i < foes.size();) {
        Foe& f = foes[i];
        // (Its owner gone from here: as if it left their list.)
        bool ownerHere = false;
        for (const Peer& q : peers) ownerHere = ownerHere || (q.id == f.owner && q.planet == f.planet);
        if (!ownerHere && !f.orphan) {
            f.orphan = true;
            if (f.kind == CRAWLER) f.c.retreat();
            if (f.kind == BAT) f.b.leave();
            if (f.kind == SERPENT) f.s.leave();
        }
        float t = f.kind == CRAWLER ? f.c.t : f.kind == BAT ? f.b.t : f.s.t;
        int st = f.state();
        bool gone = f.kind == CRAWLER ? st == (int)Crawler::State::Gone
                  : f.kind == BAT ? st == (int)Bat::State::Gone : st == (int)Serpent::State::Gone;
        if (gone || (f.orphan && t > 1.6f) || f.planet != app.dominantIdx) { foes.erase(foes.begin() + i); continue; }
        i++;
        f.hold = std::max(0.0f, f.hold - dt);
        float age = std::min(0.3f, (float)(now - f.seen)) * 60.0f;
        Vec2 to = f.orphan ? f.pos() : f.at + f.vel * age;
        Vec2 pos = f.pos();
        float k = std::min(1.0f, 0.35f * std::max(timeScale, 0.1f));
        Vec2 shown = (pos - to).length() > 150.0f ? to : pos + (to - pos) * k;
        Vec2 up = shown.normalize(), tangent(-up.y, up.x);
        if (f.kind == CRAWLER) {
            Crawler& c = f.c;
            c.local = shown;
            c.vel = f.vel;
            c.t += dt;
            c.flash = std::max(0.0f, c.flash - dt);
            c.anim += (fabsf(f.vel.dot(tangent)) * 0.11f + 0.02f) * timeScale;
            c.grounded = c.state != Crawler::State::Leaping && c.state != Crawler::State::Staggered &&
                         c.state != Crawler::State::Dying;
        } else if (f.kind == BAT) {
            Bat& b = f.b;
            b.local = shown;
            b.vel = f.vel;
            b.t += dt;
            b.flash = std::max(0.0f, b.flash - dt);
            if (b.state != Bat::State::Roosting && b.state != Bat::State::Diving) b.flap += 0.45f * timeScale;
        } else {
            Serpent& q = f.s;
            q.local = shown;
            q.vel = f.vel;
            q.t += dt;
            q.flash = std::max(0.0f, q.flash - dt / 0.25f);
            q.trail();
        }
    }
}

// Move the others along: ease what is shown toward where they said they
// were, carried on by their velocity since.
void update(float timeScale, float dt) {
    double now = nowSec();
    for (size_t i = 0; i < peers.size();) {
        if (now - peers[i].seen > 5.0) { peers.erase(peers.begin() + i); continue; }
        Peer& q = peers[i++];
        float age = (float)(now - q.seen) * 60.0f;
        if (age > 30.0f) age = 30.0f;
        Vec2 ship(q.d[1] + q.d[3] * age, q.d[2] + q.d[4] * age);
        if (q.d[0] >= 1.0f) ship = Vec2(q.d[1], q.d[2]);              // parked or wrecked: it stays put
        Vec2 astro(q.d[8] + q.d[10] * age, q.d[9] + q.d[11] * age);
        if (!q.placed) q.swingSeen = (int)q.d[29];      // (a swing made before I saw them is not played)
        // Their ship going up, seen here (not one that went up before I came).
        bool blown = q.d[0] > 2.5f;
        if (blown && !q.blown && q.placed && q.planet == app.dominantIdx)
            startBoom(dominantPlanet(), dominantPlanet().center + ship, 1.3f, false, q.lander.livery);
        q.blown = blown;
        float k = std::min(1.0f, 0.3f * std::max(timeScale, 0.1f));
        if (!q.placed || (q.ship - ship).length() > 400.0f) q.ship = ship; else q.ship += (ship - q.ship) * k;
        if (!q.placed || (q.astro - astro).length() > 200.0f) q.astro = astro; else q.astro += (astro - q.astro) * k;
        q.placed = true;
        q.lander.anim += timeScale;
        q.walker.idleAnim += timeScale * 0.08f;
        // Their blade: lit out of the hilt as it is drawn, and each swing of
        // theirs (d[29] counts them) played out here in full — a cut is over
        // too quickly to be seen a tenth of a second at a time.
        Astronaut& w = q.walker;
        bool out = q.d[7] > 0.5f && q.d[28] > 0.5f;
        w.blade = out ? std::min(1.0f, w.blade + dt / Astronaut::SWORD_IGNITE)
                      : std::max(0.0f, w.blade - dt / Astronaut::SWORD_RETRACT);
        int swing = (int)q.d[29];
        if (out && swing != q.swingSeen) {
            w.swing = std::max(0.0f, q.d[30]);
            w.swingDir = q.d[31] < 0.0f ? -1 : 1;
            w.swingAng = q.d[32];
        } else if (w.swing >= 0.0f) {
            w.swing += dt / SWORD_CUT;
            if (w.swing > 1.0f + Astronaut::SWORD_BACK) w.swing = -1.0f;
        }
        if (!out) w.swing = -1.0f;
        q.swingSeen = swing;
        // The dust off their slide, as off mine.
        if (q.planet == app.dominantIdx && q.d[7] > 0.5f && q.d[36] > 0.5f) {
            w.pos = dominantPlanet().center + q.astro;
            w.facing = q.d[12] < 0.0f ? -1 : 1;
            w.sliding = true;
            slideDust(w, Vec2(q.d[10], q.d[11]), timeScale);
        }
    }
    updateFoes(dt, timeScale);
}

// The other ships at the world you are at with their engines lit: where each
// is (planet-relative), which way it points, how hard it burns, and whether
// it is still on the pad (burning before it lifts off).
void eachBurning(const std::function<void(Vec2 ship, float rotation, float level, bool onPad)>& fn) {
    for (const Peer& q : peers) {
        if (q.planet != app.dominantIdx || !q.placed) continue;
        if (q.d[0] > 1.5f || q.d[6] <= 0.01f) continue;      // a wreck, or not burning
        fn(q.ship, q.d[5], q.d[6], q.d[0] > 0.5f);
    }
}

// The others at the world you are at, inside an active world-space batch.
void draw(Renderer2D& r) {
    const Planet& p = dominantPlanet();
    for (Peer& q : peers) {
        if (q.planet != app.dominantIdx || !q.placed) continue;
        Lander& l = q.lander;
        l.pos = p.center + q.ship;
        l.rotation = q.d[5];
        l.thrusting = q.d[6];
        l.thrustLevel = q.d[6];
        l.active = q.d[0] < 0.5f;
        l.crashed = q.d[0] > 1.5f;
        l.fuel = 1.0f;
        // Landed with the engine lit: burning on the pad before lift-off.
        l.ignition = (!l.active && !l.crashed && q.d[6] > 0.01f) ? 30.0f : 0.0f;
        l.bob = Vec2(0, 0);
        if (q.d[0] > 2.5f) drawWreck(r, p, l.pos, l.livery);
        else l.draw(r);
        if (q.d[7] < 0.5f) continue;
        Astronaut& a = q.walker;
        a.active = true;
        a.pos = p.center + q.astro;
        a.facing = q.d[12] < 0.0f ? -1 : 1;
        a.walkAnim = q.d[13];
        a.stride = q.d[14];
        a.air = q.d[15];
        a.aim = q.d[16];
        a.aimWorld = p.center + Vec2(q.d[17], q.d[18]);
        a.jetting = q.d[19] > 0.5f;
        a.swimPose = q.d[20];
        a.swimAnim = q.d[21];
        a.swimGo = q.d[22];
        // Their slide (notes.md, 2026-12-04: "Multiplayer could not see the
        // slide": the pose was never sent). An older game sends 0.
        a.slidePose = q.d[36];
        a.sliding = q.d[36] > 0.5f;
        a.swordOut = q.d[28] > 0.5f;
        if (a.swordOut) {
            a.swordAng = q.d[33];
            a.swordPoint = q.d[34];
            a.faceAim = q.d[35] > 0.5f;
        }
        a.draw(r, p);
        if (q.d[23] > 0.5f) {
            // Their hand tool: a thin beam in its color.
            bool cutter = q.d[23] > 1.5f;
            Vec2 end = p.center + Vec2(q.d[24], q.d[25]);
            float px = 1.0f / std::max(app.view.scale, 1e-4f);
            r.setBlend(Renderer2D::Blend::Additive);
            if (cutter) r.fill(0.45f, 1.0f, 0.88f, 0.75f); else r.fill(1.0f, 0.62f, 0.30f, 0.75f);
            r.line(a.muzzleWorld.x, a.muzzleWorld.y, end.x, end.y, 2.0f * px);
            r.circle(end.x, end.y, 3.0f * px, 10);
            r.setBlend(Renderer2D::Blend::Normal);
        }
    }
}

// Name tags over the others, for the page to place: "id,x,y;" in canvas pixels.
void pushLabels() {
    static std::string last;
    std::string s;
    if (app.online) {
        const Planet& p = dominantPlanet();
        Mat3 vm = app.view.matrix(app.width, app.height);
        for (const Peer& q : peers) {
            if (q.planet != app.dominantIdx || !q.placed) continue;
            Vec2 at = q.d[7] > 0.5f ? p.center + q.astro : p.center + q.ship;
            Vec2 up = (at - p.center).normalize();
            Vec2 clip = vm.transform(at + up * (q.d[7] > 0.5f ? 34.0f : 40.0f));
            char buf[64];
            snprintf(buf, sizeof(buf), "%d,%.0f,%.0f;", q.id, (clip.x * 0.5f + 0.5f) * app.width,
                     (1.0f - (clip.y * 0.5f + 0.5f)) * app.height);
            s += buf;
        }
    }
    if (s == last) return;
    last = s;
    EM_ASM({ if (window.setPeerLabels) window.setPeerLabels(UTF8ToString($0)); }, s.c_str());
}

void mineCave(Planet& p, int idx, float age) {
    Planet::CaveProp& q = p.caveProps[idx];
    CaveField::mine(q);
    if (q.goneFor < 1.0e29f) q.goneFor = std::max(0.0f, q.goneFor - age);
}

// Cave formations mined elsewhere, waiting for their world's caves to be
// built here (that happens when you first come near it).
void applyPending() {
    for (size_t i = 0; i < pendingCave.size();) {
        PendingCave& c = pendingCave[i];
        Planet& p = app.planets[c.planet];
        if (c.idx < (int)p.caveProps.size()) {
            mineCave(p, c.idx, c.age + (float)(nowSec() - c.at));
            pendingCave.erase(pendingCave.begin() + i);
        } else {
            i++;
        }
    }
}

}  // namespace Net

// ============================================================================
// The ship's exhaust. The engine does not draw a flame: it puts hot gas into a
// small fluid simulation around the ship (Plume, graphics/plume.h) and the
// gas does the rest — a jet that flickers and curls, blooms against the
// ground on the way down and spreads along it, and leaves smoke hanging in
// the air behind a climb.
//
// The grid belongs to the world the ship is at and is kept around the ship.
// In air the gas stays where the air is (with the ground) while the ship
// flies on; the thinner the air, the more it simply goes along with the ship
// (there is nothing out there to leave it behind in), until in a vacuum the
// grid rides with the ship and all there is is the flame. Looks only: none
// of it pushes on anything.
// ============================================================================
static constexpr float PLUME_JET = 10.5f;        // how fast the gas leaves the nozzle, world units a frame
static constexpr float PLUME_NOZZLE = 19.0f;     // the nozzle, world units behind the ship's center
static constexpr float PLUME_WIDTH = 3.4f;       // the jet's radius at the nozzle

// The ground is seen from a little above, so it reaches toward the viewer in
// front of its own outline: what stands on it touches it some way BELOW the
// silhouette line, where its shadow lies (drawBlobShadow). GROUND_DROP is
// that distance as a share of the shadow's size; SHIP_SHADOW is the ship's
// shadow size in ship radii. The exhaust meets the ground at the same place.
static constexpr float GROUND_DROP = 0.64f;
static constexpr float SHIP_SHADOW = 1.5f;

static void updatePlume(float timeScale) {
    Plume& pl = app.plume;
    const Lander& l = app.lander;
    if (gDebug.plume <= 0.0f) {
        if (pl.live()) pl.clear();
        app.plumeNozzleSet = false;
        return;
    }
    if (app.plumePlanet != app.dominantIdx) {
        // Another world: another frame of reference. Start clean.
        pl.clear();
        app.plumePlanet = app.dominantIdx;
        app.plumeNozzleSet = false;
        app.plumeGround = false;
    }
    bool burning = l.burning();
    bool others = false;
    if (app.online) Net::eachBurning([&](Vec2, float, float, bool) { others = true; });
    bool boom = boomFeedsPlume();
    if (!burning && !others && !boom && !pl.live()) { app.plumeNozzleSet = false; return; }

    const Planet& p = dominantPlanet();
    Vec2 ship = l.pos - p.center;
    Vec2 shipVel = l.vel - p.orbitVel;               // against the world, and its air
    // How much the air holds the gas where it is: all of it low down, none
    // of it from the thin top of the sky outward.
    float air = smoothstepf(0.0f, 0.22f, p.atmosphericDensity(l.pos.x, l.pos.y));
    Vec2 drift = shipVel * ((1.0f - air) * timeScale);
    bool moved = pl.follow(ship, drift);

    // What is ground under the grid: the rock (dug holes are open) and the
    // sea — both taken as lying where the ship's shadow does, a little below
    // their outline, so the jet goes on down past the silhouette line and
    // blooms on the ground in front of it, on its own shadow. The cells that
    // have come into the grid are looked at as it moves, and all of them
    // again now and then, in case of digging.
    app.plumeMaskAge++;
    bool nearGround = ship.length() - Plume::span() * 0.75f < p.maxSurfaceRadius();
    if (!nearGround) {
        if (app.plumeGround) { pl.openSky(); app.plumeGround = false; }
    } else {
        bool all = !app.plumeGround || app.plumeMaskAge > 45;
        if (moved || all) {
            const float drop = l.radius * SHIP_SHADOW * GROUND_DROP;
            float seaR = p.sea ? p.seaRadius() - drop : 0.0f;
            pl.markGround([&](Vec2 local) {
                float r = local.length();
                if (seaR > 0.0f && r < seaR) return true;
                if (r < 1.0f) return true;
                // (In the ground if the point `drop` above it is in the rock.)
                float k = (r + drop) / r;
                return p.rockAt(Vec2(p.center.x + local.x * k, p.center.y + local.y * k)) > 0.0f;
            }, all);
            if (all) app.plumeMaskAge = 0;
        }
        app.plumeGround = true;
    }

    // The engines: gas along the nozzle's path this frame, leaving backward.
    // A real burn is never quite steady: the jet wavers a little from side
    // to side and in strength, which is what the flame's flicker and the
    // smoke's curls grow out of.
    // `boost` (Lander::flameBoost): over 1 the engine is flaring, on the pad
    // and as the ship first climbs off it — more gas, wider, harder.
    auto burn = [&](Vec2 at, Vec2 from, Vec2 vel, float rotation, float level, float boost) {
        Vec2 back(-sind(rotation), cosd(rotation));
        Vec2 side(-back.y, back.x);
        float speed = PLUME_JET * (0.55f + 0.45f * level) * (0.92f + 0.16f * fxRand()) * (0.75f + 0.25f * boost);
        Vec2 jet = vel * air + back * speed + side * ((fxRand() - 0.5f) * 0.30f * speed);
        float amount = 1.4f * level * gDebug.plume * (0.85f + 0.30f * fxRand()) * boost * boost;
        // (On the pad the nozzle sits at, or just under, where the ground is:
        // the gas goes in over it.)
        Vec2 up = at.normalize();
        Vec2 at0 = at;
        at = pl.openAbove(at, up, Plume::CELL * 4.0f);
        from = pl.openAbove(from, up, Plume::CELL * 4.0f);
        pl.inject(from, at, jet, PLUME_WIDTH * (0.6f + 0.4f * boost), amount, 0.0f, 0.9f);
        // A jet that meets the ground close below splashes off it both ways
        // along it — the harder the closer, the flame running out from under
        // the ship over the ground where its shadow lies. (A coarse grid on
        // its own turns too little of the jet aside before the fire is spent.)
        const float SPLASH = 70.0f;
        float hit = pl.groundAlong(at0, back, SPLASH);
        if (hit >= 0.0f && back.dot(up) < -0.35f) {
            float near = 1.0f - hit / SPLASH;
            Vec2 where = pl.openAbove(at0 + back * hit, up, Plume::CELL * 4.0f);
            Vec2 along(-up.y, up.x);
            // Aimed down the ground more than across it: the side the jet
            // leans to gets more of it.
            float lean = back.dot(along);
            for (int k = -1; k <= 1; k += 2) {
                float share = 0.5f + 0.45f * lean * k;
                // (Each side starts out to the side of the jet itself, so the
                // two and the jet do not undo one another's push.)
                Vec2 v = vel * air + (along * (float)k * 1.2f + up * 0.10f) * speed;
                Vec2 a = where + along * ((float)k * PLUME_WIDTH * 1.6f);
                pl.inject(a, a + along * ((float)k * Plume::CELL * 2.0f), v, PLUME_WIDTH * 0.8f,
                          amount * near * share * 0.9f, 0.0f, 0.9f * near);
            }
        }
    };
    if (burning) {
        Vec2 nozzle = ship - l.noseDir() * PLUME_NOZZLE;
        // (Where it was a frame ago, in the gas's own frame: the medium has
        // carried that point along by `drift` since.)
        Vec2 from = app.plumeNozzleSet ? app.plumeNozzle + drift : nozzle;
        if (dist(from.x, from.y, nozzle.x, nozzle.y) > Plume::span() * 0.3f) from = nozzle;
        burn(nozzle, from, shipVel, l.rotation, l.thrustLevel > 0.3f ? l.thrustLevel : 0.3f, l.flameBoost());
        app.plumeNozzle = nozzle;
        app.plumeNozzleSet = true;
    } else {
        app.plumeNozzleSet = false;
    }
    if (others) {
        Net::eachBurning([&](Vec2 at, float rotation, float level, bool onPad) {
            Vec2 nozzle = at + Vec2(-sind(rotation), cosd(rotation)) * PLUME_NOZZLE;
            burn(nozzle, nozzle, Vec2(0, 0), rotation, level, onPad ? 2.0f : 1.0f);
        });
    }

    if (boom) boomPlume(pl, timeScale);
    // While the engine flares (the pad burn) its fire lasts longer: the big
    // flames.
    pl.tune.fireLife = 3.4f * (burning ? 1.0f + 1.5f * (l.flameBoost() - 1.0f) : 1.0f);
    // Smoke is mostly what the jet kicks up off the ground: a big cloud at
    // lift-off and landing, only a thin trail once the ship is up in the
    // sky (and it clears sooner there).
    {
        const Plume::Tuning base;
        float low = 1.0f - smoothstepf(80.0f, 500.0f, l.altitude);
        pl.tune.smokeFromFire = base.smokeFromFire * (0.25f + 0.75f * low);
        pl.tune.smokeLife = base.smokeLife * (0.55f + 0.45f * low);
    }
    pl.step(timeScale, ship.normalize(), air);
}

// Draw the exhaust: one pass over the patch of the world its grid covers.
// After the world, before the ships (the hull hides the nozzle end of it).
static void drawPlumePass() {
    Plume& pl = app.plume;
    if (!pl.live() || gDebug.plume <= 0.0f || app.plumePlanet < 0 || app.plumePlanet >= (int)app.planets.size()) return;
    const Planet& p = app.planets[app.plumePlanet];
    GLuint pr = app.plumeProgram;
    glUseProgram(pr);
    setPassViewUniforms(pr);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, app.plumeTex);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, Plume::S, Plume::S, GL_RG, GL_FLOAT, pl.texels().data());
    glUniform1i(glGetUniformLocation(pr, "u_plume"), 0);
    Vec2 o = pl.origin();
    glUniform2f(glGetUniformLocation(pr, "u_origin"), p.center.x + o.x, p.center.y + o.y);
    glUniform1f(glGetUniformLocation(pr, "u_span"), Plume::span());
    glUniform1f(glGetUniformLocation(pr, "u_cells"), (float)Plume::S);
    // Smoke is pale and takes the hour's light where the ship is; the fire
    // lights what is beside it, in its own colour.
    Vec2 up = (app.lander.pos - p.center).normalize();
    Vec2 toSun = (sunWorldPos() - p.center).normalize();
    float light[3];
    groundLight(lightParams(p), up.dot(toSun), light);
    // Near the ground it is pale grey (dust in it); up in the sky, clean
    // white vapour, with less of the fire's colour on it.
    float high = smoothstepf(80.0f, 500.0f, app.lander.altitude);
    const float low[3] = {0.84f, 0.83f, 0.82f}, sky[3] = {0.98f, 0.98f, 0.99f};
    float smoke[3];
    for (int k = 0; k < 3; k++) smoke[k] = std::min(1.0f, (low[k] + (sky[k] - low[k]) * high) * light[k]);
    glUniform3f(glGetUniformLocation(pr, "u_smoke"), smoke[0], smoke[1], smoke[2]);
    {
        float b = std::clamp(gDebug.flameBlue, 0.0f, 1.0f);
        float g = 1.0f - 0.6f * high;
        glUniform3f(glGetUniformLocation(pr, "u_glow"), (0.50f + (0.10f - 0.50f) * b) * g,
                    (0.24f + (0.22f - 0.24f) * b) * g, (0.07f + (0.44f - 0.07f) * b) * g);
        glUniform1f(glGetUniformLocation(pr, "u_blue"), b);
    }
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);   // premultiplied "over"
    // Only the part of the screen the grid covers is worth a look.
    Mat3 vm = app.view.matrix(app.width, app.height);
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (int k = 0; k < 4; k++) {
        Vec2 corner(p.center.x + o.x + ((k & 1) ? Plume::span() : 0.0f), p.center.y + o.y + ((k & 2) ? Plume::span() : 0.0f));
        Vec2 clip = vm.transform(corner);
        float sx = (clip.x * 0.5f + 0.5f) * app.width, sy = (clip.y * 0.5f + 0.5f) * app.height;
        x0 = std::min(x0, sx); x1 = std::max(x1, sx);
        y0 = std::min(y0, sy); y1 = std::max(y1, sy);
    }
    int ix0 = std::max(0, (int)std::floor(x0)), iy0 = std::max(0, (int)std::floor(y0));
    int ix1 = std::min(app.width, (int)std::ceil(x1)), iy1 = std::min(app.height, (int)std::ceil(y1));
    if (ix1 <= ix0 || iy1 <= iy0) return;
    glEnable(GL_SCISSOR_TEST);
    glScissor(ix0, iy0, ix1 - ix0, iy1 - iy0);
    glBindVertexArray(app.fsVao);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glDisable(GL_SCISSOR_TEST);
}

// ============================================================================
// Dark caves, and flares.
//
// Under the ground there is no light but what you bring. Once the player is
// down a hole, everything below the ground line goes dark — the deeper, the
// darker, until it is all but black — except what a light reaches: the
// suit's own lamp (a small pool round the player), the blade (a wider,
// coloured one while it is drawn, flaring on a swing), the glowing things
// that grow in caves, rock still hot from digging, the beam where
// it lands, and flares. A flare is thrown (G, toward the aim), falls,
// bounces once or twice off the rock and lies there burning red for half a
// minute. Traders make them from carbon and ferrite (tradeMakeFlares).
//
// One full-screen pass (kCaveDarkFrag) after everything in the world is
// drawn, before the near framing bands: it lays the dark over, with holes
// where the lights are. "Under the ground" is measured from the terrain line
// as it was before anything was dug (Planet::surfaceRadius), sampled across
// the view, so a dug shaft is as dark as a natural cave. Local to each
// player: other players' flares are not seen (flares are not sent online).
// ============================================================================

static constexpr float FLARE_LIFE = 32.0f;       // seconds a flare burns
static constexpr float FLARE_FADE = 4.0f;        // ...the last of them dying down
static constexpr float FLARE_LIGHT = 380.0f;     // how far its light reaches (world units)
static constexpr float FLARE_THROW = 7.0f;       // world units a frame, as it leaves the hand
static constexpr int FLARES_BURNING = 8;         // at once; the oldest goes out first

// `pressed`: by a press on its slot of the item bar, not its key. The pointer
// is on the bar then, not on where to throw: it goes the way you are facing.
static void throwFlare(bool pressed = false) {
    if (!app.spacewalking) return;
    if (app.pack[Items::FLARE] <= 0) { notice("No flares: a trader makes them (2 carbon, 1 ferrite)"); return; }
    const Planet& p = dominantPlanet();
    const Astronaut& a = app.astronaut;
    Vec2 up = (a.pos - p.center).normalize();
    Vec2 from = a.pos + up * 10.0f;
    Vec2 aim = a.aimWorld - from;
    // On the touch pad: the way the aim stick points, or with no thumb on it
    // the way you are facing.
    if (Input::sticksUsed()) aim = app.aimStick ? app.aimDir * 10.0f : Vec2(0.0f, 0.0f);
    else if (pressed) aim = Vec2(0.0f, 0.0f);
    if (aim.length() < 1.0f) aim = Vec2(-up.y, up.x) * (float)a.facing + up;
    aim = aim.normalize();
    // A lob: aimed a little above where you point.
    Vec2 dir = (aim + up * 0.25f).normalize();
    App::Flare f;
    f.planet = app.dominantIdx;
    f.local = from - p.center;
    f.vel = dir * FLARE_THROW;
    f.life = FLARE_LIFE;
    f.seed = fxRand() * 100.0f;
    app.thrown.push_back(f);
    if ((int)app.thrown.size() > FLARES_BURNING) app.thrown.erase(app.thrown.begin());
    app.pack[Items::FLARE]--;
    app.inventoryDirty = true;
}

// ============================================================================
// Rooms (docs/gameplay.md, *Modules*): a place of your own. The player is
// told MODULES (the user, 2026-11-30: "We should call them modules and we
// can create different modules in the future. e.g. a bio module for growing
// plants"); the code still says room.
//
// A room is a box you put up from the item bar: on the ground, in space you
// have dug out under it, or against another of yours (Planet::Room has the
// shape, Rooms the look). It does not dig for itself (the user, 2026-11-30:
// "You should have to dig out the space for a structure underground"): it
// goes where nearly all of its inside is already open, and only the scraps
// in its corners are trimmed. A trader makes them, dear on purpose (the user,
// 2026-11-30: "Build a room should probably be expensive so we don't get too
// much clutter").
//
// What a room does:
//   - Whoever stands in one, its owner or not, has their suit refilled and
//     cannot be bitten: "a stranger's nest can save you" (the user's rule).
//   - Only its owner changes it: opens its store (E inside one: materials
//     kept on that world, out of reach of a crash), packs it up again.
//   - What comes out at night cannot get in, but tears at a room standing on
//     the surface while its owner shelters there, and tears it down in the
//     end; a room under the ground they cannot touch (the user: "maybe it
//     can get destroyed on land by night monsters to encourage burrowing").
//     It mends when left alone.
//
// Shared like the tunnels: online a room goes to everyone in the system and
// stays in the server's log (Net::ROOM / ROOM_GONE; the servers pass any
// numbers on, so they needed no change). Your own rooms are in your save as
// well, so they are there when you play alone, and the log is told of any
// it lacks. Who owns one is the page's player id; that only its owner may
// take one down is each game's own rule, not the server's.
// ============================================================================
// (What a trader asks for one is MAKE_ROOM, with the till.)
static constexpr int ROOM_STORE = 60;                // what a world's store takes, for each room of yours there
static constexpr float ROOM_REACH = 150.0f;          // how far from you one can be put up
static constexpr float ROOM_CLEAR = 0.82f;           // how much of its inside must be open space (it does not dig; the scraps are trimmed)
static constexpr float ROOM_FROM_POST = 170.0f;      // ...and how far from a trading post's paving it must be
static constexpr float ROOM_FROM_SHIP = 150.0f;      // ...and from your ship
static constexpr float ROOM_TEARS = 60.0f;           // pounces it takes to tear one down (about a minute of a night's crawlers)
static constexpr float ROOM_MEND_AFTER = 12.0f;      // seconds left alone before it starts to mend...
static constexpr float ROOM_MEND_TIME = 45.0f;       // ...and to mend right through
static constexpr int ROOMS_A_WORLD = 1500;           // more than this on one world are not taken in

// Who I am, to the rooms: the page's player id, and my name as it packs it.
static double myId() {
    static double id = 0;
    if (id == 0) id = EM_ASM_DOUBLE({ return window.playerId ? window.playerId() : 1; });
    return id;
}
static int myRooms(const Planet& p) {
    int n = 0;
    for (const Planet::Room& r : p.rooms) n += r.mine ? 1 : 0;
    return n;
}
static std::array<int, Items::MATERIALS>& storeOf(int planet) {
    if ((int)app.stores.size() != (int)app.planets.size()) app.stores.assign(app.planets.size(), {});
    return app.stores[std::clamp(planet, 0, (int)app.planets.size() - 1)];
}
static int storeTotal(int planet) {
    int n = 0;
    for (int v : storeOf(planet)) n += v;
    return n;
}
static int storeSize(int planet) { return ROOM_STORE * myRooms(app.planets[planet]); }
// (For the bag's buttons, which come before all this.)
static bool inMyRoom();
static int* storeHere() { return storeOf(app.dominantIdx).data(); }
static int storeRoomHere() { return std::max(0, storeSize(app.dominantIdx) - storeTotal(app.dominantIdx)); }
// The room of mine I am standing in (the dominant world's), or -1.
static int myRoomHere() {
    const Planet& p = dominantPlanet();
    return app.spacewalking && app.inRoom >= 0 && app.inRoom < (int)p.rooms.size() && p.rooms[app.inRoom].mine ? app.inRoom : -1;
}

static bool inMyRoom() { return myRoomHere() >= 0; }

// Put a room in the world: the scraps of rock left inside it trimmed away
// (here only: every game does this for itself; its builder had to have dug
// the space), then its walls. One already there is left be.
static void addRoom(int planet, Planet::Room room) {
    if (planet < 0 || planet >= (int)app.planets.size() || app.planets[planet].isSun) return;
    Planet& p = app.planets[planet];
    for (Planet::Room& q : p.rooms)
        if (q.id == room.id) { q.logged = q.logged || room.logged; return; }
    if ((int)p.rooms.size() >= ROOMS_A_WORLD) return;
    room.mine = room.owner == myId();
    room.buried = Rooms::buried(p, room);
    Vec2 at[40];
    int n = Rooms::bites(room, at, 40);
    bool active = planet == app.activeFieldIdx;
    Planet::digQuiet = true;
    for (int k = 0; k < n; k++) {
        Vec2 world = p.center + at[k];
        CarveMap::Rect rc = p.dig(world, Rooms::BITE);
        if (active && !rc.empty()) {
            uploadCarveRegion(rc);
            Deposits::revealNear(p, world, Rooms::BITE);
        }
    }
    Planet::digQuiet = false;
    // Whatever grew where it stands goes.
    NearField::Frame f;
    f.viewAngle = atan2d(room.local.y, room.local.x);
    f.halfSpanDeg = (Planet::Room::REACH + 120.0f) / (p.baseRadius * DEG2RAD);
    NearField::uproot(p, f, p.center + room.local, Planet::Room::REACH * 0.8f);
    p.rooms.push_back(room);
    // Where it stands on another of its builder's, or one of theirs stands
    // on it: the way through between them is cleared (Rooms::passage).
    Planet::digQuiet = true;
    for (const Planet::Room& q : p.rooms) {
        if (q.id == room.id || q.owner != room.owner) continue;
        Vec2 f = room.frame(q.local);
        if (fabsf(f.x) > 2.0f || fabsf(fabsf(f.y) - Planet::Room::H) > 2.0f) continue;
        Vec2 way[2];
        Rooms::passage(f.y > 0.0f ? room : q, way);
        for (int k = 0; k < 2; k++) {
            CarveMap::Rect rc = p.dig(p.center + way[k], Rooms::PASS);
            if (active && !rc.empty()) uploadCarveRegion(rc);
        }
    }
    Planet::digQuiet = false;
    p.roomsNear(playerPos() - p.center);
    app.inventoryDirty = true;
}
static void removeRoom(int planet, double id) {
    if (planet < 0 || planet >= (int)app.planets.size()) return;
    Planet& p = app.planets[planet];
    for (size_t k = 0; k < p.rooms.size(); k++)
        if (p.rooms[k].id == id) { p.rooms.erase(p.rooms.begin() + k); break; }
    p.roomsNear(playerPos() - p.center);
    if (planet == app.dominantIdx) app.inRoom = -1;
    app.inventoryDirty = true;
}
static void sendRoom(int planet, Planet::Room& r) {
    if (!app.online) return;
    double v[12] = {(double)Net::ROOM, (double)planet, r.local.x, r.local.y, r.rot, r.id, r.owner, (double)r.hue,
                    r.by[0], r.by[1], r.by[2], r.by[3]};
    Net::ops(v, 12);
    r.logged = true;
}
static void sendRoomGone(int planet, const Planet::Room& r) {
    double v[4] = {(double)Net::ROOM_GONE, (double)planet, r.id, r.owner};
    Net::ops(v, 4);
}
// Someone has put a room up, or taken one down (or the server's log says so).
extern "C" EMSCRIPTEN_KEEPALIVE void netRoom(int kind, int planet, double a, double b, double c, double d, double e,
                                             double f, double g, double h, double i, double j) {
    if (planet < 0 || planet >= (int)app.planets.size() || app.planets[planet].isSun) return;
    Planet& p = app.planets[planet];
    if (kind == Net::ROOM) {
        float far = p.baseRadius * 3.0f;
        if (!(fabs(a) < far && fabs(b) < far && fabs(c) <= 720.0 && d > 0.0 && e > 0.0)) return;
        Planet::Room r;
        r.local = Vec2((float)a, (float)b);
        r.rot = (float)c;
        r.id = d;
        r.owner = e;
        r.hue = (int)std::clamp(f, 0.0, 360.0);
        r.by[0] = g; r.by[1] = h; r.by[2] = i; r.by[3] = j;
        r.logged = true;
        addRoom(planet, r);
    } else if (kind == Net::ROOM_GONE) {
        for (const Planet::Room& q : p.rooms)
            if (q.id == a && q.owner == b) { removeRoom(planet, a); break; }
    }
}
static void publishRooms();
extern "C" EMSCRIPTEN_KEEPALIVE void netLogDone() { publishRooms(); tellNests(); }
// Online, once the log is in (and again when a saved game is taken up): tell
// it of any room of mine it lacks (built while playing alone).
static void publishRooms() {
    if (!app.online) return;
    for (int i = 0; i < (int)app.planets.size(); i++)
        for (Planet::Room& r : app.planets[i].rooms)
            if (r.mine && !r.logged) sendRoom(i, r);
}

// Bits of wall thrown off a room (planet-local point).
static void roomDebris(const Planet& p, const Planet::Room& room, Vec2 local, int n) {
    Vec2 up(cosd(room.rot), sind(room.rot)), side(-up.y, up.x);
    float plate[3] = {0.70f, 0.73f, 0.78f};
    Vec2 at = p.center + local - up * NearField::WALK_DROP;
    for (int i = 0; i < n; i++) {
        Vec2 v = up * (0.6f + 1.6f * fxRand()) + side * ((fxRand() - 0.5f) * 3.0f);
        spawnParticle(at + side * ((fxRand() - 0.5f) * 14.0f), v, 0.5f + 0.5f * fxRand(), 1.3f + 1.5f * fxRand(), plate, 7);
    }
}

// Where a room aimed at a world point would go, and whether it may be put
// up there (`why` says why not).
static bool roomSpot(Vec2 aim, Planet::Room& out, std::string& why) {
    Planet& p = dominantPlanet();
    const Astronaut& a = app.astronaut;
    Vec2 up = (a.pos - p.center).normalize();
    Vec2 chest = a.pos + up * Astronaut::BODY_UP;
    Vec2 d = aim - chest;
    float len = d.length();
    if (len > ROOM_REACH) aim = chest + d * (ROOM_REACH / len);
    Vec2 local = aim - p.center;
    out = Planet::Room();
    // Aimed at one of my rooms, or anywhere a room there would stand less
    // than a room's length clear of it: it goes against that one (a room put
    // up nearly beside another, with a sliver of rock between, is never what
    // was meant).
    const Planet::Room* to = nullptr;
    float best = 1e9f;
    for (const Planet::Room& q : p.rooms) {
        if (!q.mine || !q.holds(local, Planet::Room::W * 1.5f)) continue;
        Vec2 f = q.frame(local);
        float m = std::max(fabsf(f.x) / Planet::Room::W, fabsf(f.y) / Planet::Room::H);
        if (m < best) { best = m; to = &q; }
    }
    if (to) {
        out = Rooms::beside(*to, local);
    } else {
        out.rot = roundf(atan2d(local.y, local.x) * 1000.0f) / 1000.0f;
        out.local = local;
        // A room does not dig for itself. Aimed at open air (above the
        // ground, or in space dug out under it) it is set down on whatever
        // is under the aim, its floor level with the highest point of the
        // ground beneath it: nothing of the ground comes up into it, and on
        // a slope the downhill end stands clear. Aimed at rock just under
        // the surface (the ground at your feet, a hillside) it is set on the
        // ground above. Aimed at rock deeper down, the outline shows where
        // it would be, and it cannot be built until that space is dug.
        Vec2 u(cosd(out.rot), sind(out.rot)), t(-u.y, u.x);
        const float hh = Planet::Room::H * 0.5f, hw = Planet::Room::W * 0.5f;
        bool open = p.rockAt(aim) <= 0.0f;
        if (!open && !Rooms::buried(p, out)) {
            for (float k = 2.0f; k <= 240.0f; k += 2.0f) {
                if (p.rockAt(aim + u * k) <= 0.0f) {
                    aim = aim + u * (k + hh);
                    local = aim - p.center;
                    open = true;
                    break;
                }
            }
        }
        if (open) {
            // How high the ground stands under each part of it, measured
            // from the aim's own height: down to the first rock, or, where
            // the ground is already higher than the aim (a slope, the aim
            // held low), up to where it ends. A column that is rock for a
            // long way up is a wall, not ground, and is left out.
            float top = -1e9f;
            for (int e = -6; e <= 6; e++) {
                Vec2 col = aim + t * (e * (hw - 4.0f) / 6.0f);
                if (p.rockAt(col) > 0.0f) {
                    for (float k = 2.0f; k <= 40.0f; k += 2.0f)
                        if (p.rockAt(col + u * k) <= 0.0f) { top = std::max(top, k); break; }
                } else {
                    for (float k = 0.0f; k <= 300.0f; k += 2.0f)
                        if (p.rockAt(col - u * k) > 0.0f) { top = std::max(top, -k); break; }
                }
            }
            if (top < -1e8f) { why = "Nothing under it to stand on"; return false; }
            // Its floor on the highest of that.
            out.local = local + u * (top + hh - Planet::Room::WALL);
        }
    }
    out.local = Vec2(roundf(out.local.x * 100.0f) / 100.0f, roundf(out.local.y * 100.0f) / 100.0f);
    out.owner = myId();
    out.mine = true;
    out.hue = app.myHue;

    if (app.dominantIdx != app.activeFieldIdx || !p.carve.ready()) { why = "It cannot be built here"; return false; }
    if ((int)p.rooms.size() >= ROOMS_A_WORLD) { why = "This world has all the modules it can hold"; return false; }
    for (const Planet::Room& q : p.rooms)
        if (Rooms::overlap(q, out)) { why = "There is a module there already"; return false; }
    // There has to be space for it: it does not dig.
    float clear = Rooms::clear(p, out);
    if (clear < ROOM_CLEAR) {
        why = "Dig out the space for it first (" + std::to_string((int)(clear * 100.0f)) + "% clear)";
        return false;
    }
    for (int k = -1; k <= 1; k++) {
        Vec2 foot = p.center + out.unframe(Vec2(k * Planet::Room::W * 0.5f, -Planet::Room::H * 0.5f));
        if (Outposts::onPaving(p, foot, ROOM_FROM_POST)) { why = "Too close to the trading post"; return false; }
    }
    Vec2 mid = p.center + out.local;
    if (app.state == LANDED && app.stuckIdx == app.dominantIdx &&
        dist(mid.x, mid.y, app.lander.pos.x, app.lander.pos.y) < ROOM_FROM_SHIP) { why = "Too close to your ship"; return false; }
    // Not with a wall through you.
    Vec2 me = a.pos - p.center;
    if (out.wall(me) > -Astronaut::FOOT_R - 1.0f || out.wall(me + up * Astronaut::BODY_UP) > -Astronaut::BODY_R - 1.0f ||
        out.wall(me + up * Astronaut::HEAD_UP) > -Astronaut::HEAD_R - 1.0f) { why = "Stand clear of where its walls go"; return false; }
    if (app.pack[Items::ROOM] <= 0) { why = "No module to put up: a trader makes them"; return false; }
    return true;
}

static void placeRoom(Planet::Room room) {
    Planet& p = dominantPlanet();
    room.id = floor(EM_ASM_DOUBLE({ return 1 + Math.random() * 281474976710000; }));
    room.owner = myId();
    for (int k = 0; k < 4; k++) room.by[k] = EM_ASM_DOUBLE({ return window.playerNamePacked ? window.playerNamePacked($0) : 0; }, k);
    room.hue = app.myHue;
    room.hp = 1.0f;
    size_t had = p.rooms.size();
    addRoom(app.dominantIdx, room);
    if (p.rooms.size() == had) return;                  // (it did not go in: nothing is spent)
    bool first = !(app.flags & App::F_ROOMED);
    app.flags |= App::F_ROOMED;
    app.pack[Items::ROOM]--;
    app.inventoryDirty = true;
    Planet::Room& made = p.rooms.back();
    sendRoom(app.dominantIdx, made);
    for (int k = -2; k <= 2; k++)
        roomDebris(p, made, made.unframe(Vec2(k * 22.0f, -Planet::Room::H * 0.5f)), 4);
    if (app.pack[Items::ROOM] <= 0) app.placing = false;
    if (first) {
        showEvent("A module of your own",
                  made.buried ? "Down here nothing can get at it. Inside, your suit refills; E opens its store."
                              : "Inside, your suit refills; E opens its store. Out here crawlers will tear at it by night: "
                                "under the ground they cannot.");
    } else {
        notice(made.buried ? "Module built, under the ground" : "Module built");
    }
    saveGame();
}

// Should the trapdoors be open to the player this frame? (See Planet::hatchesOpen.)
static bool hatchWanted() {
    const Planet& p = dominantPlanet();
    const Astronaut& a = app.astronaut;
    Vec2 me = a.pos - p.center, up = me.normalize();
    bool any = false;
    for (const Planet::Room& r : p.rooms) {
        if (!r.hatchUp || !r.holds(me, Planet::Room::H)) continue;
        any = true;
        if (r.inHatch(me, Astronaut::FOOT_R) || r.inHatch(me + up * Astronaut::BODY_UP, Astronaut::BODY_R) ||
            r.inHatch(me + up * Astronaut::HEAD_UP, Astronaut::HEAD_R)) return true;
    }
    if (!any) return false;
    bool down = Input::isKeyDown(Input::KEY_S) || Input::isKeyDown(Input::KEY_DOWN);
    return down || a.vel.dot(up) > 0.15f || a.jetting || app.climb != 0;
}

// A module's roof and floor hold you up, whatever is pressing down on you.
// They are thin, and the figure is three circles (feet, chest, head) each
// pushed clear of the rock on its own: where rock hangs low over a roof, the
// push on the head carried the feet down through the roof, and the figure
// ended up astride it, feet inside the module and chest above. (The user:
// "I stood on top of my module and then walk right to the edge of it but
// then got stuck in the ground on my roof".) So after its step: feet under
// the top of a module's roof or floor with the chest above it are set back
// on top. Its head may be in the rock overhead for the moment; it is on its
// feet and can walk back out.
static void keepOnFloors() {
    Astronaut& a = app.astronaut;
    const Planet& p = dominantPlanet();
    Vec2 me = a.pos - p.center;
    const float hw = Planet::Room::W * 0.5f, hh = Planet::Room::H * 0.5f, T = Planet::Room::WALL;
    bool through = app.climb != 0 || app.hanging || hatchWanted();      // (going through a trapdoor)
    for (const Planet::Room& r : p.rooms) {
        if (!r.holds(me, 50.0f)) continue;
        Vec2 f = r.frame(me);
        if (fabsf(f.x) > hw + 1.0f) continue;
        Vec2 u(cosd(r.rot), sind(r.rot));
        for (int slab = 0; slab < 2; slab++) {
            float top = slab == 0 ? hh : -hh + T;                    // the roof's top, the floor's
            bool hatch = slab == 0 ? r.hatchUp : r.hatchDown;
            if (hatch && through && f.x > Planet::Room::HATCH_X0 - 2.0f && f.x < Planet::Room::HATCH_X1 + 2.0f) continue;
            float stand = top + Astronaut::FOOT_R;
            // On it already; or so far under it that it is simply below it,
            // not astride (the net under this, pullFree, has the rest).
            if (f.y >= stand - 0.5f || f.y < top - 22.0f) continue;
            a.pos = a.pos + u * (stand - f.y);
            float down = a.vel.dot(u);
            if (down < 0.0f) a.vel = a.vel - u * down;
            a.grounded = true;
            return;
        }
    }
}

// Pulled free. Two things can hold the figure fast in the spaces round what
// players build, whatever the shape of rock and wall that does it:
//   - WEDGED: trying to move and getting nowhere for over a second, and not
//     simply standing against a wall: off its feet (its feet through a gap
//     its body will not follow, a slot narrower than it is) or pressed
//     between a floor and something over its head;
//   - IN A WALL: part of it inside a module's wall. A module's floor and
//     roof are thin, and where rock hangs low over a roof the figure's head
//     is pushed down and its feet go into the roof, then through it.
// Either way it is set down at the nearest spot where the whole of it is
// clear and it would stand on its feet. (The user was stuck three times in a
// day round their modules; this is the net under all of them.)
static void pullFree(float dt) {
    Astronaut& a = app.astronaut;
    const Planet& p = dominantPlanet();
    Vec2 me = a.pos - p.center;
    Vec2 up = me.normalize(), side(-up.y, up.x);
    // In a module's wall? (Not while going through a trapdoor.)
    bool inWall = false;
    if (app.climb == 0 && !app.hanging && !hatchWanted()) {
        for (const Planet::Room& r : p.rooms) {
            if (!r.holds(me, 60.0f)) continue;
            if (r.wall(me) > 1.0f || r.wall(me + up * Astronaut::BODY_UP) > 1.0f || r.wall(me + up * Astronaut::HEAD_UP) > 1.0f) { inWall = true; break; }
        }
    }
    bool wedged = false;
    bool trying = Input::isKeyDown(Input::KEY_A) || Input::isKeyDown(Input::KEY_D) || Input::isKeyDown(Input::KEY_W) ||
                  Input::isKeyDown(Input::KEY_LEFT) || Input::isKeyDown(Input::KEY_RIGHT) || Input::isKeyDown(Input::KEY_UP) ||
                  Input::isKeyDown(Input::KEY_SPACE);
    if (!trying || a.wet > 0.0f || app.climb != 0 || app.hanging || (me - app.stuckAt).length() > 2.5f) {
        app.stuckAt = me;
        app.stuckFor = 0.0f;
    } else {
        app.stuckFor += dt;
        if (app.stuckFor >= 1.1f) {
            app.stuckFor = 0.0f;
            // Standing against a wall is not being wedged: on its feet,
            // with nothing pressing down on its head.
            Vec2 head = a.pos + up * Astronaut::HEAD_UP;
            bool pressed = p.rockAt(head) > -Astronaut::HEAD_R - 0.6f && p.normalAt(head).dot(up) < -0.3f;
            wedged = !a.grounded || pressed;
        }
    }
    if (!inWall && !wedged) return;

    // Is the whole figure clear at a spot, by a little?
    auto clear = [&](Vec2 local, float margin) {
        Vec2 u = local.normalize(), w = p.center + local;
        return p.rockAt(w) < -Astronaut::FOOT_R - margin && p.rockAt(w + u * Astronaut::BODY_UP) < -Astronaut::BODY_R - margin &&
               p.rockAt(w + u * Astronaut::HEAD_UP) < -Astronaut::HEAD_R - margin;
    };
    // Where it would come to stand if set down there: clear to begin with,
    // then straight down until there is something under its feet. Not a spot
    // where its body would catch first (over the slot it is in), nor one
    // with nothing under it.
    auto settle = [&](Vec2 local, Vec2& out) {
        if (!clear(local, 1.0f)) return false;
        Vec2 u = local.normalize();
        for (float k = 0.0f; k <= 90.0f; k += 2.0f) {
            Vec2 q = local - u * k;
            if (p.rockAt(p.center + q - u * 3.0f) > -Astronaut::FOOT_R) { out = q; return true; }
            if (!clear(q - u * 2.0f, 0.5f)) return false;
        }
        return false;
    };
    // The nearest such spot: looking up and to the sides before down.
    for (float r = 6.0f; r <= 120.0f; r += 6.0f) {
        for (int k = 0; k < 16; k++) {
            float ang = 90.0f + (k % 2 ? 1.0f : -1.0f) * 22.5f * (float)((k + 1) / 2);
            Vec2 at = me + side * (cosd(ang) * r) + up * (sind(ang) * r), stand;
            if (!settle(at, stand)) continue;
            a.pos = p.center + stand;
            a.vel = Vec2(0, 0);
            a.grounded = false;
            app.stuckAt = stand;
            app.stuckFor = 0.0f;
            if (wedged) notice("You were wedged: pulled free");
            return;
        }
    }
}

// On the ladder: up at a steady pace, down the same, or holding on where you
// are. (The figure's own step would have it fall, or snap back to the floor
// it has just left.)
static constexpr float CLIMB_SPEED = 1.5f;      // world units a frame
static void climbLadder(float timeScale) {
    if (app.climb == 0 && !app.hanging) return;
    const Planet& p = dominantPlanet();
    Astronaut& a = app.astronaut;
    Vec2 me = a.pos - p.center;
    float r = std::max(1.0f, me.length());
    Vec2 up = me * (1.0f / r), side(-up.y, up.x);
    float g = p.gravity / (r * r);
    // (What gravity will take this frame is put back, so the pace is the pace.)
    a.vel = side * (a.vel.dot(side) * 0.6f) + up * ((float)app.climb * CLIMB_SPEED + g * timeScale);
    a.grounded = false;
    a.jumpGrace = std::max(a.jumpGrace, 2.0f);
}

// The room in hand: where it would go (the ghost), and a click to build it.
static void updatePlacing() {
    app.ghostOn = false;
    if (app.placing && (!app.spacewalking || app.pack[Items::ROOM] <= 0)) app.placing = false;
    bool down = Input::isMouseDown();
    if (!app.placing) { app.prevPlaceDown = true; return; }
    float mx = Input::getMouseX(), my = Input::getMouseY();
    if (mx >= 0.0f && !app.mapMode && app.tradePost < 0) {
        const Planet& p = dominantPlanet();
        Vec2 up = (app.astronaut.pos - p.center).normalize();
        // (The pointer is on the picture, which is drawn WALK_DROP low.)
        Vec2 aim = screenToWorld(mx, my) + up * NearField::WALK_DROP;
        app.ghostOk = roomSpot(aim, app.ghost, app.ghostWhy);
        app.ghostOn = true;
        if (down && !app.prevPlaceDown) {
            if (app.ghostOk) placeRoom(app.ghost);
            else notice(app.ghostWhy);
        }
    }
    app.prevPlaceDown = down;
}

// Torn at by something that came out at night (planet-local point).
static void tearRoom(Planet& p, int idx, Vec2 at) {
    if (idx < 0 || idx >= (int)p.rooms.size()) return;
    Planet::Room& room = p.rooms[idx];
    if (!room.mine || room.buried) return;
    room.hp -= 1.0f / ROOM_TEARS;
    room.torn = 0.0f;
    roomDebris(p, room, at, 7);
    if (!app.tornTold) {
        app.tornTold = true;
        notice("They are tearing at your module: cut them down. Under the ground or under cement they could not reach it");
    }
    if (room.hp > 0.0f) return;
    Planet::Room gone = room;
    for (int k = -2; k <= 2; k++)
        for (int j = -1; j <= 1; j++)
            roomDebris(p, gone, gone.unframe(Vec2(k * 22.0f, j * 30.0f)), 5);
    int planet = Net::planetIndex(p);
    sendRoomGone(planet, gone);
    removeRoom(planet, gone.id);
    showEvent("Your module is torn down", "What you stored is safe: it opens again from another module of yours on this world. "
                                          "A module under the ground, or covered in cement, is out of their reach.");
    saveGame();
}

// Each frame on foot: the room you are in, its owner's name the first time
// (a stranger's), rooms mending, the name tags, the HUD's way home.
static void updateRooms(float dt) {
    Planet& p = dominantPlanet();
    p.roomsNear(playerPos() - p.center);
    int in = -1;
    if (app.spacewalking) {
        Vec2 up = (app.astronaut.pos - p.center).normalize();
        Vec2 chest = app.astronaut.pos + up * Astronaut::BODY_UP - p.center;
        for (int k = 0; k < (int)p.rooms.size(); k++)
            if (p.rooms[k].holds(chest)) { in = k; break; }
    }
    if (in != app.inRoom) app.inventoryDirty = true;
    app.inRoom = in;
    if (in >= 0 && !p.rooms[in].mine && p.rooms[in].id != app.roomNoted) {
        const Planet::Room& r = p.rooms[in];
        app.roomNoted = r.id;
        EM_ASM({
            if (window.showNotice) window.showNotice(window.roomName($0, $1, $2, $3, 0) + ': you are safe in here, and your suit refills');
        }, r.by[0], r.by[1], r.by[2], r.by[3]);
    }
    if (in < 0) app.roomNoted = 0;
    for (Planet::Room& r : p.rooms) {
        r.torn += dt;
        if (r.mine && r.hp < 1.0f && r.torn > ROOM_MEND_AFTER) r.hp = std::min(1.0f, r.hp + dt / ROOM_MEND_TIME);
    }
    // A module is shut to the eye from outside (the user, 2026-12-01: "the
    // room should be hidden when you're outside of it"). Its inside shows to
    // whoever is in it, and with it the modules joined to it: the nest you
    // are in is open, every other is a closed hull.
    {
        static std::vector<char> in;
        in.assign(p.rooms.size(), 0);
        if (app.inRoom >= 0 && app.inRoom < (int)p.rooms.size()) {
            static std::vector<int> todo;
            todo.assign(1, app.inRoom);
            in[app.inRoom] = 1;
            while (!todo.empty()) {
                const Planet::Room& a = p.rooms[todo.back()];
                todo.pop_back();
                for (int j = 0; j < (int)p.rooms.size(); j++) {
                    if (in[j] || p.rooms[j].owner != a.owner) continue;
                    Vec2 f = a.frame(p.rooms[j].local);
                    bool beside = fabsf(fabsf(f.x) - Planet::Room::W) < 2.0f && fabsf(f.y) < 2.0f;
                    bool stacked = fabsf(fabsf(f.y) - Planet::Room::H) < 2.0f && fabsf(f.x) < 2.0f;
                    if (beside || stacked) { in[j] = 1; todo.push_back(j); }
                }
            }
        }
        float step = dt / 0.22f;
        for (size_t k = 0; k < p.rooms.size(); k++) {
            float want = in[k] ? 1.0f : 0.0f, &o = p.rooms[k].open;
            o = fabsf(want - o) <= step ? want : o + (want > o ? step : -step);
        }
    }

    // Name tags, over the rooms near enough to read: "x,y,mine,hue,n0,n1,n2,n3;".
    std::string tags;
    if (app.spacewalking && !app.mapMode && !app.titleOpen) {
        Mat3 vm = app.view.matrix(app.width, app.height);
        Vec2 me = app.astronaut.pos - p.center;
        for (size_t k = 0; k < p.rooms.size(); k++) {
            const Planet::Room& r = p.rooms[k];
            float d = (r.local - me).length();
            if (d > 420.0f) continue;
            if (r.buried && app.inHole < 0.5f) continue;
            // One tag a builder: on the nearest of their rooms (a nest is one
            // home). None while you are inside one of theirs: it would sit on
            // your head, and you know where you are.
            if (app.inRoom >= 0 && app.inRoom < (int)p.rooms.size() && p.rooms[app.inRoom].owner == r.owner) continue;
            bool nearer = false;
            for (size_t j = 0; j < p.rooms.size() && !nearer; j++) {
                const Planet::Room& q = p.rooms[j];
                if (j == k || q.owner != r.owner || (q.buried && app.inHole < 0.5f)) continue;
                float dq = (q.local - me).length();
                nearer = dq < d || (dq == d && j < k);
            }
            if (nearer) continue;
            Vec2 top = p.center + r.unframe(Vec2(0.0f, Planet::Room::H * 0.5f + (r.buried ? -14.0f : 26.0f)));
            Vec2 clip = vm.transform(top - Vec2(cosd(r.rot), sind(r.rot)) * NearField::WALK_DROP);
            char buf[160];
            snprintf(buf, sizeof(buf), "%.0f,%.0f,%d,%d,%.0f,%.0f,%.0f,%.0f;", (clip.x * 0.5f + 0.5f) * app.width,
                     (1.0f - (clip.y * 0.5f + 0.5f)) * app.height, r.mine ? 1 : 0, r.hue, r.by[0], r.by[1], r.by[2], r.by[3]);
            tags += buf;
        }
    }
    if (tags != app.roomLabels) {
        app.roomLabels = tags;
        EM_ASM({ if (window.setRoomLabels) window.setRoomLabels(UTF8ToString($0)); }, tags.c_str());
    }

    // The HUD: how far along the ground to the nearest room of mine here,
    // and whether it is on the screen (the page tags the edge it is past
    // only when it is not).
    float along = 0.0f;
    bool show = false, seen = false;
    if (!p.isSun && !app.mapMode && (app.spacewalking || app.state != PLAYING || app.lander.altitude < 6000.0f)) {
        Vec2 at = playerPos() - p.center;
        float here = atan2d(at.y, at.x), bestD = 1e12f;
        for (const Planet::Room& r : p.rooms) {
            if (!r.mine) continue;
            float da = atan2d(r.local.y, r.local.x) - here;
            da -= 360.0f * roundf(da / 360.0f);
            float d = da * DEG2RAD * p.baseRadius;
            if (fabsf(d) < bestD) {
                bestD = fabsf(d); along = d; show = true;
                Vec2 sc = worldToScreen(p.center + r.local);
                seen = fabsf(sc.x - app.width * 0.5f) < app.width * 0.5f - 20.0f && fabsf(sc.y - app.height * 0.5f) < app.height * 0.5f;
            }
        }
    }
    float ad = fabsf(along);
    int bucket = ad < 1000.0f ? (int)(ad / 10.0f) : 100 + (int)(ad / 100.0f);
    int key = show ? (((app.dominantIdx * 8192 + bucket) * 2 + (along > 0.0f ? 1 : 0)) * 2 + (app.inRoom >= 0 ? 1 : 0)) * 2 + (seen ? 1 : 0) : -1;
    if (key != app.homeHudKey) {
        app.homeHudKey = key;
        EM_ASM({ if (window.setHomeHint) window.setHomeHint($0, $1, $2, $3); }, along, show ? 1 : 0, myRoomHere() >= 0 ? 1 : 0, seen ? 1 : 0);
    }
}

// The bag's button, in one of your rooms: fold it up and take it with you.
extern "C" EMSCRIPTEN_KEEPALIVE int roomPackUp() {
    int idx = myRoomHere();
    if (idx < 0) return 0;
    Planet& p = dominantPlanet();
    if (app.pack[Items::ROOM] >= Items::def(Items::ROOM).carry) { notice("You can carry no more modules"); return 0; }
    Planet::Room gone = p.rooms[idx];
    sendRoomGone(app.dominantIdx, gone);
    removeRoom(app.dominantIdx, gone.id);
    addItem(Items::ROOM, 1);
    roomDebris(p, gone, gone.local, 10);
    notice(storeTotal(app.dominantIdx) > 0 && myRooms(p) == 0
               ? "Module packed up. What you stored here waits for your next module on this world"
               : "Module packed up");
    saveGame();
    return 1;
}

// What the save keeps of this system for you: what is in your stores, and
// your rooms (the same block goes in the page's memory of the system when you
// leave it). "stores: worlds, then MATERIALS a world; rooms: how many, then
// for each: world, x * 100, y * 100, rot * 1000, id, hue, name x 4".
static void homeNumbers(std::vector<long long>& v) {
    // (Nothing in any store: no worlds are written, and the block is short.)
    int kept = 0;
    for (int i = 0; i < (int)app.planets.size(); i++) kept += storeTotal(i);
    v.push_back(kept > 0 ? (long long)app.planets.size() : 0);
    for (int i = 0; kept > 0 && i < (int)app.planets.size(); i++)
        for (int k = 0; k < Items::MATERIALS; k++) v.push_back(storeOf(i)[k]);
    size_t at = v.size();
    v.push_back(0);
    long long n = 0;
    for (int i = 0; i < (int)app.planets.size(); i++)
        for (const Planet::Room& r : app.planets[i].rooms) {
            if (!r.mine) continue;
            v.push_back(i);
            v.push_back((long long)llround(r.local.x * 100.0));
            v.push_back((long long)llround(r.local.y * 100.0));
            v.push_back((long long)llround(r.rot * 1000.0));
            v.push_back((long long)r.id);
            v.push_back(r.hue);
            for (int k = 0; k < 4; k++) v.push_back((long long)r.by[k]);
            n++;
        }
    v[at] = n;
}
// ...and back, from `at(i)` (a save, or the page's memory). Returns the
// index after the block. Rooms the world already has are left be.
static int readHome(const std::function<double(int)>& at, int i) {
    int worlds = (int)at(i++);
    if (worlds < 0 || worlds > 64) return i;
    for (int w = 0; w < worlds; w++)
        for (int k = 0; k < Items::MATERIALS; k++) {
            int n = std::max(0, (int)at(i++));
            if (w < (int)app.planets.size()) storeOf(w)[k] = n;
        }
    int rooms = (int)at(i++);
    if (rooms < 0 || rooms > 4096) return i;
    for (int n = 0; n < rooms; n++) {
        Planet::Room r;
        int planet = (int)at(i++);
        double x = at(i++), y = at(i++);
        r.local = Vec2((float)(x / 100.0), (float)(y / 100.0));
        r.rot = (float)(at(i++) / 1000.0);
        r.id = at(i++);
        r.hue = (int)at(i++);
        for (int k = 0; k < 4; k++) r.by[k] = at(i++);
        r.owner = myId();
        if (r.id > 0) addRoom(planet, r);
    }
    app.inventoryDirty = true;
    return i;
}

// ============================================================================
// The item bar: what is in your hands and at your hip, on foot. One slot a
// thing, in the order the bar at the foot of the screen shows them
// (shell.html: BAR) and the number keys pick them — so a new thing to use is
// a slot here, not a new key. Two kinds of slot:
//   HELD   you take it in hand and the fire button works it: the beam and
//          the blade (app.toolMode is the slot);
//   QUICK  used at once, whatever is in your hand: a flare, the scanner's
//          pulse. The blade stays out.
// A quick slot is on the bar once the thing is yours.
// ============================================================================
//   BUILD  taken in hand like a tool, and the fire button puts one up where
//          the pointer shows it (a room). Taking a tool puts it away.
//   (Dirt, the last slot, is a BUILD slot too: in hand, the fire button
//   builds with the dirt the beam has dug. See updateBuild.)
enum BarSlot { BAR_BEAM = 0, BAR_BLADE, BAR_FLARE, BAR_SCAN, BAR_ROOM, BAR_DIRT, BAR_SLOTS };
static constexpr int BAR_HELD = 2;          // the first two are held

static bool barHas(int slot) {
    if (slot == BAR_FLARE) return app.pack[Items::FLARE] > 0 || ((app.everHeld >> Items::FLARE) & 1u);
    if (slot == BAR_SCAN) return app.upgrades[Trade::Scanner] > 0;
    if (slot == BAR_ROOM) return app.pack[Items::ROOM] > 0 || ((app.everHeld >> Items::ROOM) & 1u);
    if (slot == BAR_BLADE) return hasBlade();       // (a trader gives it, mending your hull)
    if (slot == BAR_DIRT) return app.dirt > 0 || app.dirtEver;   // (once the beam has dug some)
    return true;
}
// A slot's key, or a press on it: take the tool in hand, or use the thing.
static void barUse(int slot, bool pressed = false) {
    if (!app.spacewalking || slot < 0 || slot >= BAR_SLOTS || (slot == BAR_BLADE && !hasBlade())) return;
    if (slot < BAR_HELD) { app.toolMode = slot; app.placing = false; app.building = false; }
    else if (slot == BAR_DIRT) {
        // In hand (the blade put away), or away again: the beam back.
        app.building = !app.building;
        app.placing = false;
        app.toolMode = 0;
        app.buildTimer = 0.0f;
    }
    else if (slot == BAR_FLARE) throwFlare(pressed);
    else if (slot == BAR_SCAN) scanPulse();
    else if (slot == BAR_ROOM) {
        // In hand, or away again.
        if (app.placing) app.placing = false;
        else if (app.pack[Items::ROOM] > 0) { app.placing = true; app.prevPlaceDown = true; app.building = false; }
        else notice("No module to put up: a trader makes them");
    }
}
// What the bar shows, for the page (window.updateBar): "on foot | the slot in
// hand | then a slot each: on the bar, how many (-1 = not counted), level,
// meter (0..50), busy, second level". The beam's level is its Drill beam
// upgrade and its second its Collector; the meter is the beam's heat and the
// scanner's recharge; busy is overheated / recharging.
static std::string barState() {
    std::string t = std::to_string((int)app.spacewalking) + "|" +
                    std::to_string(app.placing ? (int)BAR_ROOM : app.building ? (int)BAR_DIRT : app.toolMode) + "|";
    for (int k = 0; k < BAR_SLOTS; k++) {
        int count = -1, level = 0, meter = 0, busy = 0, level2 = 0;
        if (k == BAR_BEAM) {
            level = app.upgrades[Trade::Cutter];
            level2 = app.upgrades[Trade::Laser];
            meter = (int)lroundf(app.cutHeat * 50.0f);
            busy = app.cutOverheat;
        } else if (k == BAR_FLARE) count = app.pack[Items::FLARE];
        else if (k == BAR_ROOM) count = app.pack[Items::ROOM];
        else if (k == BAR_DIRT) count = app.dirt;
        else if (k == BAR_SCAN) {
            meter = (int)lroundf(std::clamp(app.scanCooldown / SCAN_RECHARGE, 0.0f, 1.0f) * 50.0f);
            busy = app.scanCooldown > 0.0f;
        }
        t += std::to_string((int)barHas(k)) + "," + std::to_string(count) + "," + std::to_string(level) + "," +
             std::to_string(meter) + "," + std::to_string(busy) + "," + std::to_string(level2) + ";";
    }
    return t;
}

static void updateFlares(float dt, float timeScale) {
    // Down a hole without a flare, the first time: say how to get some.
    // (Not in a module: its lamp is on.)
    if (app.spacewalking && app.inHole > 0.9f && !app.darkHinted && gDebug.caveDark > 0.0f && app.inRoom < 0 && !gObjBlade) {
        app.darkHinted = true;
        notice(app.pack[Items::FLARE] <= 0 ? "It is dark down here. Traders make flares"
               : Input::sticksUsed() ? "It is dark down here: Flare, on the bar, throws one"
                                     : "It is dark down here: 3 throws a flare");
    }
    // Out on foot in the full dark of night, the first time: the blade is a
    // light. (Not with it drawn already, nor in a module or down a hole,
    // where the lamp or the line above has it.)
    if (app.spacewalking && app.nightShown > 0.8f && !app.nightHinted && app.inHole < 0.5f && app.inRoom < 0) {
        app.nightHinted = true;
        if (!hasBlade())
            notice("It is dark out here, and the crawlers are coming out. Your ship keeps you safe");
        else if (!app.astronaut.swordOut)
            notice(Input::sticksUsed() ? "It is dark out here. Your blade is a light: Blade, on the bar"
                                       : "It is dark out here. Your blade is a light: 2 draws it");
    }
    for (size_t i = 0; i < app.thrown.size();) {
        App::Flare& f = app.thrown[i];
        f.life -= dt;
        if (f.life <= 0.0f || f.planet < 0 || f.planet >= (int)app.planets.size()) {
            app.thrown.erase(app.thrown.begin() + i);
            continue;
        }
        const Planet& p = app.planets[f.planet];
        if (!f.resting) {
            // Falls under the world's gravity, and bounces off the rock,
            // losing most of its speed each time, until it lies still.
            float r = f.local.length();
            Vec2 down = f.local * (-1.0f / std::max(r, 1.0f));
            f.vel = f.vel * (1.0f - 0.004f * timeScale) + down * (p.gravity / std::max(r * r, 1.0f) * timeScale);
            int steps = std::max(1, (int)std::ceil(f.vel.length() * timeScale / 3.0f));
            for (int k = 0; k < steps; k++) {
                Vec2 next = f.local + f.vel * (timeScale / steps);
                if (p.rockAt(p.center + next) > 0.0f) {
                    Vec2 n = p.normalAt(p.center + f.local);
                    float into = f.vel.dot(n);
                    if (into < 0.0f) f.vel = (f.vel - n * (1.6f * into)) * 0.45f;
                    if (f.vel.length() < 0.6f) { f.resting = true; f.vel = Vec2(0, 0); }
                    break;
                }
                f.local = next;
            }
        }
        // Sparks and a little smoke off the burning end (only where you are).
        if (f.planet == app.dominantIdx && f.life > FLARE_FADE) {
            static const float sparkCol[3] = {1.0f, 0.45f, 0.30f};
            if (fxRand() < 0.35f * timeScale) {
                Vec2 up = f.local.normalize();
                float ang = fxRand() * 360.0f, sp = 0.6f + fxRand() * 1.6f;
                spawnParticle(p.center + f.local + up * 2.0f, up * 0.8f + Vec2(cosd(ang), sind(ang)) * sp,
                              0.3f + fxRand() * 0.4f, 1.0f + fxRand() * 1.0f, sparkCol, 2);
            }
        }
        i++;
    }
}

// How bright a flare is now (0..1), flickering, dying down at the end.
static float flareGlow(const App::Flare& f, float time) {
    float k = std::min(1.0f, f.life / FLARE_FADE);
    float flick = 0.86f + 0.08f * sinf(time * 7.3f + f.seed) + 0.06f * sinf(time * 13.1f + f.seed * 2.0f);
    return k * flick;
}

static void drawFlares(float time) {
    Renderer2D& r = app.renderer;
    for (const App::Flare& f : app.thrown) {
        if (f.planet != app.dominantIdx) continue;
        const Planet& p = app.planets[f.planet];
        Vec2 at = p.center + f.local;
        Vec2 up = f.local.normalize();
        float g = flareGlow(f, time);
        // The stick, lying along the ground once it rests (tumbling in the air).
        float rot = f.resting ? atan2d(up.y, up.x) + 90.0f : time * 600.0f + f.seed * 40.0f;
        r.pushMatrix();
        r.translate(at.x, at.y);
        r.rotate(rot);
        r.fill(0.42f, 0.10f, 0.08f, 1.0f);
        r.quad(-4.0f, -1.2f, 4.0f, -1.2f, 4.0f, 1.2f, -4.0f, 1.2f);
        r.setBlend(Renderer2D::Blend::Additive);
        r.fill(1.0f, 0.30f, 0.18f, 0.20f * g);
        r.circle(4.0f, 0.0f, 16.0f * g);
        r.fill(1.0f, 0.45f, 0.30f, 0.45f * g);
        r.circle(4.0f, 0.0f, 6.0f * g);
        r.fill(1.0f, 0.92f, 0.80f, 0.9f * g);
        r.circle(4.0f, 0.0f, 2.2f);
        r.setBlend(Renderer2D::Blend::Normal);
        r.popMatrix();
    }
}

// ============================================================================
// Dark nights.
//
// (The user, 2026-12-04: "We should make it dark at night like it is in the
// caves.") Where the sun is down, the land is as the caves are: the ground
// and everything standing on it goes dark, all but black, except what a
// light reaches. The sky does not: it keeps its night colour and its stars,
// so the land and its trees stand against it as shapes, and you find your
// way by them and by what is lit: your own lamp and blade, flares, your
// ship, a trading post's lanterns, a module's lamp. A crawler out of your
// light is its two eyes (drawNightEyes).
//
// It is the cave's pass (drawDark, kCaveDarkFrag) with a second term: by the
// sun's height at each pixel, coming on through dusk. What keeps it off the
// sky: the ground it measures for itself, as the body pass draws it (so the
// land's edge against the sky is as smooth as the ground's own), and what
// stands and walks on the ground is drawn between markWorld(true) and
// markWorld(false), which marks the pixels it covers in the stencil; night
// goes on those pixels whole. Emitted light drawn additively (halos,
// flames) leaves no mark (Renderer2D::stencilMark), so a glow is not a dark
// disc on the sky. Open water is not marked either: a sea keeps the sky's
// light on it, and shows where the shore is.
//
// Only near the ground: it fades off as the camera pulls back and on the
// climb out of the sky, where the night side is the dim half of a disc, as
// it was.
// ============================================================================
static const GLuint WORLD_STENCIL_BIT = 0x40;
static bool gWorldMarking = false;      // this frame marks the world (there is night in view)
static bool gWorldMarkOn = false;       // ...and is marking now

// The sun's height (the dot of "up" with the way to the star) at which the
// dark is full, and at which it begins. Air keeps a dusk; without it the
// dark comes at once.
static void nightEdge(const Planet& p, float edge[2]) {
    bool air = p.atmosphere && !p.isSun;
    edge[0] = air ? -0.38f : -0.14f;
    edge[1] = air ? -0.04f : -0.01f;
}

// How dark night is in this view, at its darkest (0 = none of it this
// frame: the knob is off, the camera is far back, or we are out of the sky).
static float nightStrength() {
    float k = std::clamp(gDebug.nightDark, 0.0f, 1.0f);
    if (k <= 0.0f) return 0.0f;
    float zoomK = app.view.scale / (gDebug.cameraGroundZoom > 1e-4f ? gDebug.cameraGroundZoom : 1e-4f);
    return k * (1.0f - climbRamp()) * smoothstepf(0.22f, 0.45f, zoomK);
}

// How much of that there is where a point of the dominant world is (0 by
// day .. 1 in the night).
static float nightAt(Vec2 world) {
    const Planet& p = dominantPlanet();
    float edge[2];
    nightEdge(p, edge);
    return 1.0f - smoothstepf(edge[0], edge[1], sunHeight(p, world - p.center));
}

// Is any of the view in the night? (Decided once a frame, before the world
// is drawn: whether to mark it.)
static void beginWorldMarks() {
    gWorldMarking = gWorldMarkOn = false;
    app.renderer.stencilMark = 0;
    if (nightStrength() <= 0.01f || !app.caveDarkProgram) return;
    const Planet& p = dominantPlanet();
    if (p.isSun) return;
    float edge[2];
    nightEdge(p, edge);
    Vec2 focus(app.view.focusX, app.view.focusY);
    // (The sun's height changes by at most this much from the middle of the
    // view to its corners.)
    float reach = 0.5f * sqrtf((float)app.width * app.width + (float)app.height * app.height) / app.view.scale;
    float margin = reach / std::max((focus - p.center).length(), 1.0f);
    gWorldMarking = sunHeight(p, focus - p.center) - margin < edge[1];
}

// Bracket the drawing of what is of the world (not the sky, the weather or
// loose light) with these. Not inside a Renderer2D batch: it draws when it
// ends.
static void markWorld(bool on) {
    if (!gWorldMarking) return;
    gWorldMarkOn = on;
    app.renderer.stencilMark = on ? WORLD_STENCIL_BIT : 0;
    if (on) {
        glEnable(GL_STENCIL_TEST);
        glStencilMask(WORLD_STENCIL_BIT);
        glStencilFunc(GL_ALWAYS, WORLD_STENCIL_BIT, WORLD_STENCIL_BIT);
        glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
    } else {
        glStencilMask(0xFF);
        glDisable(GL_STENCIL_TEST);
    }
}

// What the ship gives off at night: its cabin and the lamp under it (thrown
// down past the tail, so a pilot sees the ground coming and a parked ship
// stands in a pool of light), and the engine's flame.
static constexpr float SHIP_LIGHT = 260.0f;         // how far the lamp reaches to the sides (world units)
static constexpr float SHIP_LIGHT_AIM = 0.5f;       // ...that much further down, that much less far up
static constexpr float SHIP_FLAME_LIGHT = 240.0f;   // the flame's, at full thrust
// A trading post's: the lantern on its mast, and the stone lamp at each end
// of the paving.
static constexpr float POST_LIGHT = 330.0f;
static constexpr float POST_EDGE_LIGHT = 120.0f;

// The dark, under the ground and by night, laid over the frame with holes
// where the lights are.
static void drawDark() {
    if (!app.caveDarkProgram) return;
    float cave = app.spacewalking ? std::clamp(gDebug.caveDark, 0.0f, 1.0f) * app.inHole : 0.0f;
    float night = gWorldMarking ? nightStrength() : 0.0f;
    if (cave <= 0.01f) cave = 0.0f;
    if (night <= 0.01f) night = 0.0f;
    app.nightShown = night * nightAt(playerPos());
    if (cave <= 0.0f && night <= 0.0f) return;
    const Planet& p = dominantPlanet();
    GLuint pr = app.caveDarkProgram;
    glUseProgram(pr);
    setPassViewUniforms(pr);
    glUniform2f(glGetUniformLocation(pr, "u_center"), p.center.x, p.center.y);
    // The ground line across the view.
    const int SAMPLES = 64;
    float va = atan2d(app.view.focusY - p.center.y, app.view.focusX - p.center.x);
    float span = 0.5f * sqrtf((float)app.width * app.width + (float)app.height * app.height) / app.view.scale /
                 std::max(p.baseRadius, 1.0f) * RAD2DEG * 1.15f;
    span = std::min(span, 179.0f);
    float surf[SAMPLES];
    for (int k = 0; k < SAMPLES; k++) surf[k] = p.surfaceRadius(va - span + 2.0f * span * k / (SAMPLES - 1));
    glUniform1f(glGetUniformLocation(pr, "u_angle0"), va);
    glUniform1f(glGetUniformLocation(pr, "u_span"), span);
    glUniform1fv(glGetUniformLocation(pr, "u_surf"), SAMPLES, surf);
    glUniform1f(glGetUniformLocation(pr, "u_dark"), cave);
    {
        Vec2 toSun = (sunWorldPos() - p.center).normalize();
        float edge[2];
        nightEdge(p, edge);
        glUniform2f(glGetUniformLocation(pr, "u_toSun"), toSun.x, toSun.y);
        glUniform2f(glGetUniformLocation(pr, "u_nightEdge"), edge[0], edge[1]);
        // The ground, as the body pass has it (its textures, its grid).
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, app.terrainTex);
        glUniform1i(glGetUniformLocation(pr, "u_terrainTex"), 0);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, app.fieldTex);
        glUniform1i(glGetUniformLocation(pr, "u_fieldTex"), 1);
        glActiveTexture(GL_TEXTURE0);
        glUniform1i(glGetUniformLocation(pr, "u_row"), app.dominantIdx);
        bool live = app.activeFieldIdx == app.dominantIdx;
        glUniform1f(glGetUniformLocation(pr, "u_fieldOn"), live ? 1.0f : 0.0f);
        if (live) {
            const TerrainField& f = p.field;
            glUniform2f(glGetUniformLocation(pr, "u_fieldOrigin"), f.originX(), f.originY());
            glUniform1f(glGetUniformLocation(pr, "u_fieldCell"), f.cellSize());
            glUniform2f(glGetUniformLocation(pr, "u_fieldSize"), (float)f.cornersX(), (float)f.cornersY());
        } else {
            glUniform2f(glGetUniformLocation(pr, "u_fieldOrigin"), 0.0f, 0.0f);
            glUniform1f(glGetUniformLocation(pr, "u_fieldCell"), 250.0f);
            glUniform2f(glGetUniformLocation(pr, "u_fieldSize"), 1.0f, 1.0f);
        }
    }

    // The lights. (There are only so many: what matters most first.)
    const int MAX_LIGHTS = 32;
    float L[MAX_LIGHTS * 4] = {0}, C[MAX_LIGHTS * 3] = {0}, A[MAX_LIGHTS * 2] = {0};
    int n = 0;
    // (`aim`: which way it throws its light, times how much of it — under 1.)
    auto add = [&](Vec2 at, float radius, float strength, float r, float g, float b, Vec2 aim = Vec2(0, 0)) {
        if (n >= MAX_LIGHTS || radius <= 1.0f || strength <= 0.0f) return;
        L[n * 4] = at.x; L[n * 4 + 1] = at.y; L[n * 4 + 2] = radius; L[n * 4 + 3] = strength;
        C[n * 3] = r; C[n * 3 + 1] = g; C[n * 3 + 2] = b;
        A[n * 2] = aim.x; A[n * 2 + 1] = aim.y;
        n++;
    };
    float time = (float)emscripten_get_now() * 0.001f;
    // How far from the middle of the view a light can be and still matter.
    Vec2 focus(app.view.focusX, app.view.focusY);
    float viewReach = 0.5f * sqrtf((float)app.width * app.width + (float)app.height * app.height) / app.view.scale;
    // Someone on foot: the suit's lamp, the blade, the jetpack's flame.
    // (`jetGlow`: 0..1, how far the flame's light is on.)
    auto walker = [&](const Astronaut& a, float jetGlow, bool mine) {
        Vec2 up = (a.pos - p.center).normalize();
        // The suit's lamp: just round you.
        // (Charm::LANTERN: a light to see by, and more than twice as far.)
        {
            bool lantern = mine && wears(Charm::LANTERN);
            add(a.pos + up * 8.0f, gDebug.caveLamp * (lantern ? Charm::LANTERN_REACH : 1.0f),
                std::clamp(lantern ? std::max(Charm::LANTERN_BRIGHT, gDebug.caveLampBright) : gDebug.caveLampBright, 0.0f, 1.0f),
                1.0f, 0.93f, 0.80f);
        }
        // The blade, drawn: a wider pool in its colour, from the blade
        // and thrown the way it points — further ahead, less far behind (the
        // way it is held: a cut goes by too fast to swing the light with it) —
        // and reaching a little further on a cut.
        if (a.blade > 0.0f) {
            const float* gl = a.livery.glow;
            float reach = std::max(0.0f, gDebug.caveSwordReach);
            float held = a.swordHeld();
            Vec2 dir = Vec2(-up.y, up.x) * sind(held) - up * cosd(held);
            add(a.pos + up * 4.0f + dir * 16.0f, (reach + (mine ? SWORD_LIGHT_CUT * app.swordGlow : 0.0f)) * a.blade,
                std::clamp(gDebug.caveSwordBright, 0.0f, 1.0f), gl[0], gl[1], gl[2],
                dir * std::clamp(gDebug.caveSwordAim, 0.0f, 0.9f));
        }
        // The jetpack's flame: a warm, flickering pool at the nozzle (behind
        // and below the back).
        if (jetGlow > 0.01f) {
            Vec2 right(-up.y, up.x);
            Vec2 nozzle = a.pos - right * (6.0f * (float)a.facing) - up * 12.0f;
            float flick = 0.88f + 0.12f * sinf(time * 37.0f) * sinf(time * 23.0f + 1.3f);
            add(nozzle, std::max(0.0f, gDebug.caveJetLight) * (0.6f + 0.4f * jetGlow) * flick,
                0.9f * jetGlow, 1.0f, 0.62f, 0.28f);
        }
    };
    // A ship: its lamp, and its engine while it burns. (A wreck is dark.)
    auto ship = [&](const Lander& l) {
        if (l.crashed || (l.pos - focus).length() > viewReach + SHIP_LIGHT * 2.0f) return;
        Vec2 nose = l.noseDir();
        const float* gl = l.livery.glow;
        add(l.pos, SHIP_LIGHT, 0.85f, 0.55f + 0.45f * gl[0], 0.55f + 0.45f * gl[1], 0.50f + 0.45f * gl[2],
            nose * -SHIP_LIGHT_AIM);
        if (l.burning()) {
            float fb = std::clamp(gDebug.flameBlue, 0.0f, 1.0f);
            float flick = 0.90f + 0.10f * sinf(time * 31.0f) * sinf(time * 19.0f + 0.7f);
            float burn = std::clamp(l.thrustLevel, 0.0f, 1.0f);
            add(l.pos - nose * 30.0f, SHIP_FLAME_LIGHT * (0.5f + 0.5f * burn) * flick, std::min(1.0f, 0.4f + 0.6f * burn),
                1.0f - 0.45f * fb, 0.58f + 0.22f * fb, 0.26f + 0.74f * fb);
        }
    };
    const Astronaut& a = app.astronaut;
    // The jetpack's light eases in and out with the burn rather than snapping.
    app.jetGlow += ((a.jetting ? 1.0f : 0.0f) - app.jetGlow) * (a.jetting ? 0.35f : 0.18f);
    if (app.spacewalking) walker(a, app.jetGlow, true);
    // A ship going up lights everything round it; the ship growing you
    // again, the ground by it; what you lost, a little round it.
    for (const Boom& b : gBooms) {
        if (b.planet != app.dominantIdx || b.t > 1.6f) continue;
        float k = 1.0f - b.t / 1.6f;
        add(p.center + b.local, 700.0f * b.size * (0.5f + 0.5f * k), std::min(1.0f, 1.4f * k), 1.0f, 0.62f, 0.30f);
    }
    if (regrowing() && gRegrowPlanet == app.dominantIdx)
        add(p.center + gRegrowLocal, 170.0f, 0.85f, a.livery.glow[0], a.livery.glow[1], a.livery.glow[2]);
    for (const Lost& d : gLost)
        if (d.planet == app.dominantIdx && (p.center + d.local - focus).length() < viewReach + 200.0f)
            add(p.center + d.local, 120.0f, 0.7f, a.livery.glow[0], a.livery.glow[1], a.livery.glow[2]);
    if (night > 0.0f) ship(app.lander);
    for (const App::Flare& f : app.thrown) {
        if (f.planet != app.dominantIdx) continue;
        float g = flareGlow(f, time);
        add(p.center + f.local, FLARE_LIGHT * (0.55f + 0.45f * g), std::min(1.0f, 1.2f * g), 1.0f, 0.32f, 0.20f);
    }
    // The trading posts in view: the lantern, and the lamps at the ends of
    // the paving (they stay lit through the night: a post is found by them).
    if (night > 0.0f) {
        const float perDeg = std::max(p.baseRadius, 1.0f) * DEG2RAD;
        for (const Planet::Outpost& o : p.outposts) {
            Vec2 g = Outposts::ground(p, o);
            if ((g - focus).length() > viewReach + POST_LIGHT + Outposts::PAVED) continue;
            Vec2 up = (g - p.center).normalize(), right(-up.y, up.x);
            float pulse = 0.94f + 0.06f * sinf(time * 1.6f + o.angle);
            add(g + right * 52.0f + up * 78.0f, POST_LIGHT * pulse, 0.92f, 1.0f, 0.84f, 0.56f);
            for (int side = -1; side <= 1; side += 2) {
                float ang = o.angle + side * (Outposts::PAVED - 19.0f) / perDeg;
                float r = p.surfaceRadius(ang) + 14.0f;
                add(p.center + Vec2(cosd(ang), sind(ang)) * r, POST_EDGE_LIGHT, 0.80f, 1.0f, 0.84f, 0.56f);
            }
        }
    }
    // The nests of an infested world: the light in their sacs, a little
    // way round each.
    for (const Planet::Nest& nest : p.nests) {
        if (nest.hp <= 0 || !infestOn()) continue;
        Vec2 h = Infestation::heart(p, nest);
        if ((h - focus).length() > viewReach + 200.0f) continue;
        add(h, 150.0f + 12.0f * sinf(time * 1.6f + nest.angle), 0.6f, NEST_GLOW[0], NEST_GLOW[1], NEST_GLOW[2]);
    }
    // The lamps of the rooms near enough to matter (the nearest first: there
    // are only so many lights).
    {
        Vec2 me = playerPos() - p.center;
        int lit = 0;
        for (const Planet::Room& room : p.rooms) {
            if (lit >= 6 || (room.local - me).length() > 900.0f) continue;
            // (Shut, only what comes through its porthole.)
            add(p.center + room.unframe(Vec2(6.0f, 8.0f)) - Vec2(cosd(room.rot), sind(room.rot)) * NearField::WALK_DROP,
                80.0f + 70.0f * room.open, 0.55f + 0.40f * room.open, 1.0f, 0.84f, 0.58f);
            lit++;
        }
    }
    // The chests: one still shut glows, one being opened flares.
    {
        ChestLight cl[4];
        int m = chestLights(cl, 4);
        for (int k = 0; k < m; k++)
            add(cl[k].pos, cl[k].radius, cl[k].strength, cl[k].col[0], cl[k].col[1], cl[k].col[2]);
    }
    // The other players here: each their own lamp and blade, and their ships.
    {
        int shown = 0;
        for (const Net::Peer& q : Net::peers) {
            if (shown >= 4 || q.planet != app.dominantIdx || !q.placed) continue;
            bool onFoot = q.d[7] > 0.5f;
            Vec2 at = p.center + (onFoot ? q.astro : q.ship);
            if ((at - focus).length() > viewReach + SHIP_LIGHT * 2.0f) continue;
            if (onFoot) walker(q.walker, q.walker.jetting ? 1.0f : 0.0f, false);
            if (night > 0.0f) ship(q.lander);
            shown++;
        }
    }
    // The ship's beam, where it lands.
    if (night > 0.0f && app.lander.beamOn) add(app.lander.beamEnd, 110.0f, 0.7f, 0.45f, 1.0f, 0.88f);
    // The beam where it lands, and rock its digging has just heated.
    if (app.laserOn) add(app.laserEnd, 60.0f, 0.8f, 1.0f, 0.75f, 0.5f);
    for (const App::Burn& b : app.burns)
        if (b.heat > 0.05f) add(p.center + b.local, 30.0f + 50.0f * b.heat, b.heat, 1.0f, 0.4f, 0.1f);
    // What glows in the caves.
    if (app.dominantIdx == app.activeFieldIdx && p.carve.ready()) {
        CaveField::Light cl[12];
        int m = CaveField::lights(p, caveFrame(0.0f), cl, std::min(12, MAX_LIGHTS - n));
        for (int k = 0; k < m; k++) add(cl[k].pos, cl[k].radius * 1.6f, 0.55f, cl[k].r, cl[k].g, cl[k].b);
    }
    glUniform4fv(glGetUniformLocation(pr, "u_light"), MAX_LIGHTS, L);
    glUniform3fv(glGetUniformLocation(pr, "u_lightCol"), MAX_LIGHTS, C);
    glUniform2fv(glGetUniformLocation(pr, "u_lightAim"), MAX_LIGHTS, A);
    glUniform1i(glGetUniformLocation(pr, "u_lightCount"), n);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glBindVertexArray(app.fsVao);
    GLint landLoc = glGetUniformLocation(pr, "u_land");
    glUniform1f(glGetUniformLocation(pr, "u_night"), night);
    glUniform1f(landLoc, 1.0f);
    if (night <= 0.0f) {
        // By day: the caves alone, wherever they are.
        glDrawArrays(GL_TRIANGLES, 0, 6);
        return;
    }
    // Night (and the caves' dark with it): on what is marked as standing on
    // the world, all of it...
    glEnable(GL_STENCIL_TEST);
    glStencilMask(0);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    glStencilFunc(GL_EQUAL, WORLD_STENCIL_BIT, WORLD_STENCIL_BIT);
    glUniform1f(landLoc, 0.0f);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    // ...and everywhere else, on the ground: as much of each pixel as is ground.
    glStencilFunc(GL_NOTEQUAL, WORLD_STENCIL_BIT, WORLD_STENCIL_BIT);
    glUniform1f(landLoc, 1.0f);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glStencilMask(0xFF);
    glDisable(GL_STENCIL_TEST);
}

// A crawler's eyes are light: drawn again over night's dark, they are what
// you see of one that is out of your lights — two embers coming. (Not of one
// down a hole you are not in: the ground in front hides it.)
static void drawNightEyes(float time) {
    if (!gWorldMarking || app.crawlerPlanet != app.dominantIdx) return;
    float strength = nightStrength();
    if (strength <= 0.01f) return;
    const Planet& p = dominantPlanet();
    float body[3], shade[3];
    crawlerTones(p, body, shade);
    bool any = false;
    auto eyes = [&](const Crawler& c) {
        if (c.state == Crawler::State::Gone) return;
        if (strength * nightAt(p.center + c.local) < 0.35f) return;
        float under = p.surfaceRadius(atan2d(c.local.y, c.local.x)) - c.local.length();
        if (under > 6.0f && app.inHole < 0.5f) return;
        if (!any) { app.renderer.begin(app.view.matrix(app.width, app.height), app.width, app.height); any = true; }
        c.draw(app.renderer, p, body, shade, time, true);
    };
    // (...and what is lit of a nest's fliers.)
    auto lit = [&](const Bat& b) {
        if (!b.brood() || b.state == Bat::State::Gone) return;
        if (strength * nightAt(p.center + b.local) < 0.35f) return;
        if (!any) { app.renderer.begin(app.view.matrix(app.width, app.height), app.width, app.height); any = true; }
        b.draw(app.renderer, p, body, shade, time, 1.0f, true);
    };
    for (const Crawler& c : app.crawlers) eyes(c);
    for (const Bat& b : app.bats) lit(b);
    for (const Net::Foe& f : Net::foes) {
        if (f.planet != app.dominantIdx || !f.placed) continue;
        if (f.kind == Net::CRAWLER) eyes(f.c);
        else if (f.kind == Net::BAT) lit(f.b);
    }
    if (any) app.renderer.end();
}

// A nest's sacs are light too: drawn again over night's dark, with the
// eyes.
static void drawNestGlow(float time) {
    if (!gWorldMarking || !infestOn()) return;
    const Planet& p = dominantPlanet();
    if (p.nests.empty() || nightStrength() * nightAt(playerPos()) < 0.3f) return;
    app.renderer.begin(app.view.matrix(app.width, app.height), app.width, app.height);
    Infestation::draw(app.renderer, p, nearFrame(time), true);
    app.renderer.end();
}

// ---- What the page calls (window.net) ----------------------------------------

// Joined a room: the clock (ms since the room opened) and my id. Called before
// the log is replayed and before the game starts.
extern "C" EMSCRIPTEN_KEEPALIVE void netWelcome(int id, double clockMs) {
    app.online = true;
    app.netId = id;
    app.warp = 1;
    app.worldFrames = clockMs * 0.06;
    for (int k = 0; k < 2; k++)
        for (Planet& p : app.planets) p.advanceTo(app.planets, app.worldFrames);
    Net::peers.clear();
    Net::foes.clear();
}

// Lost the server: carry on alone, the world as it is.
extern "C" EMSCRIPTEN_KEEPALIVE void netLost() {
    app.online = false;
    Net::peers.clear();
    Net::foes.clear();
    Net::pushLabels();
}

// Another player's state, a value at a time, then committed.
extern "C" EMSCRIPTEN_KEEPALIVE void netPeerSet(int i, float v) {
    if (i >= 0 && i < Net::STATE) Net::incoming[i] = v;
}
// My colour, for the ship and the suit together.
extern "C" EMSCRIPTEN_KEEPALIVE void netMyHue(int hue) { setMyHue(hue); }
extern "C" EMSCRIPTEN_KEEPALIVE void netPeerCommit(int id, int planet, int hue, int foes) {
    if (id == app.netId || planet < 0 || planet >= (int)app.planets.size()) return;
    Net::Peer* q = nullptr;
    for (Net::Peer& p : Net::peers) if (p.id == id) q = &p;
    if (!q) {
        Net::peers.push_back(Net::Peer());
        q = &Net::peers.back();
        q->id = id;
        q->lander.reset();
        q->walker.spawn(Vec2(0, 0));
    }
    if (q->planet != planet) q->placed = false;
    q->planet = planet;
    if (hue >= 0 && (int)q->lander.livery.hue != hue % 360) {
        q->lander.livery.set((float)hue);
        q->walker.livery = q->lander.livery;
    }
    // (An older game sends fewer numbers: the rest are 0.)
    for (int i = 0; i < Net::STATE; i++) { q->d[i] = Net::incoming[i]; Net::incoming[i] = 0.0f; }
    q->seen = Net::nowSec();
    Net::takeFoes(id, planet, foes);
}
// Their creatures, a number at a time (Net::FOE each), before the commit.
extern "C" EMSCRIPTEN_KEEPALIVE void netFoeSet(int i, float v) {
    if (i >= 0 && i < Net::MAX_FOES * Net::FOE) Net::foeIn[i] = v;
}
// A cut by another player (`from`) on a creature of mine (`key`: netId * 4 +
// kind), pushing it along (px, py): the creature takes it as from my own
// blade, but what it leaves is theirs.
extern "C" EMSCRIPTEN_KEEPALIVE void netHit(int from, int key, float px, float py) {
    (void)from;
    if (app.crawlerPlanet != app.dominantIdx) return;
    int id = key >> 2, kind = key & 3;
    Vec2 push(px, py);
    if (push.length() > 1e-3f) push = push.normalize();
    if (kind == Net::CRAWLER) {
        for (Crawler& c : app.crawlers) if (c.netId == id && c.hittable()) { c.hit(push); return; }
    } else if (kind == Net::BAT) {
        for (Bat& b : app.bats)
            if (b.netId == id && b.hittable()) {
                if (b.hit(push))
                    app.batGone[app.dominantIdx * 1000000 + b.roostId] = app.worldFrames / 60.0 + gDebug.batBack * 60.0;
                return;
            }
    } else if (kind == Net::SERPENT) {
        for (Serpent& q : app.serpents)
            if (q.netId == id && q.hittable()) {
                if (q.hit(push)) app.serpentBackAt = app.worldFrames / 60.0 + SERPENT_BACK;
                return;
            }
    }
}
extern "C" EMSCRIPTEN_KEEPALIVE void netBye(int id) {
    for (size_t i = 0; i < Net::peers.size(); i++)
        if (Net::peers[i].id == id) { Net::peers.erase(Net::peers.begin() + i); break; }
}

// A change to the world from someone else (or from the log, on joining):
// `age` is how long ago it happened, in seconds.
extern "C" EMSCRIPTEN_KEEPALIVE void netOp(int kind, int planet, double a, double b, double c, double d, float age) {
    if (planet < 0 || planet >= (int)app.planets.size() || app.planets[planet].isSun) return;
    Planet& p = app.planets[planet];
    bool active = planet == app.activeFieldIdx;
    switch (kind) {
    case Net::DIG: {
        Vec2 local((float)a, (float)b), world = p.center + local;
        float radius = (float)c;
        Planet::digQuiet = true;
        CarveMap::Rect rc = p.dig(world, radius);
        Planet::digQuiet = false;
        if (active && !rc.empty()) {
            uploadCarveRegion(rc);
            Deposits::revealNear(p, world, radius);
        }
        // Whatever grew on ground that is now gone goes with it.
        NearField::Frame f;
        f.viewAngle = atan2d(local.y, local.x);
        f.halfSpanDeg = (radius + 120.0f) / (p.baseRadius * DEG2RAD);
        NearField::uproot(p, f, world, radius + 4.0f);
        break;
    }
    case Net::FILL: {
        Vec2 local((float)a, (float)b), world = p.center + local;
        Planet::digQuiet = true;
        CarveMap::Rect rc = p.fill(world, (float)c);
        Planet::digQuiet = false;
        if (active && !rc.empty()) uploadCarveRegion(rc);
        NearField::Frame f;
        f.viewAngle = atan2d(local.y, local.x);
        f.halfSpanDeg = ((float)c + 120.0f) / (p.baseRadius * DEG2RAD);
        NearField::uproot(p, f, world, (float)c);
        break;
    }
    case Net::HARVEST: {
        int i = (int)a;
        if (i < 0 || i >= (int)p.harvest.size()) break;
        Planet::Harvestable& h = p.harvest[i];
        NearField::harvest(p, h);
        h.regrowIn -= age;
        if (h.regrowIn < 0.0f) {
            h.grow = std::min(1.0f, -h.regrowIn / 5.0f);
            h.regrowIn = 0.0f;
        }
        break;
    }
    case Net::CAVE: {
        int i = (int)a;
        if (i < 0) break;
        if (i < (int)p.caveProps.size()) Net::mineCave(p, i, age);
        else Net::pendingCave.push_back({planet, i, age, Net::nowSec()});
        break;
    }
    case Net::ORE_GONE: {
        unsigned long long id = (unsigned long long)a;
        auto it = p.oreSeen.find(id);
        if (it == p.oreSeen.end()) p.oreSeen[id] = -1;          // never shows here
        else if (it->second >= 0) {
            Planet::Ore& o = p.ores[it->second];
            o.mined = true;
            o.hp = 0.0f;
        }
        break;
    }
    case Net::NEST: {
        // A cut on a nest of an infested world (`a` which, `b` the cuts it
        // has left): from someone here now, or from the log.
        int i = (int)a, hp = std::max(0, (int)b);
        if (i < 0 || i >= (int)p.nests.size()) break;
        Planet::Nest& n = p.nests[i];
        if (hp <= 0) n.logged = true;
        if (hp >= n.hp) break;
        if (age > 20.0f || planet != app.dominantIdx) {
            // Long since, or on a world I am not at: it is as they left it.
            n.hp = hp;
            n.roused = true;
            Infestation::settle(p, infestOn());
            app.navHudKey = -1;
        } else {
            while (n.hp > hp) cutNest(i, Vec2(0, 0), false);
        }
        break;
    }
    case Net::STOCK: {
        int post = (int)a, slot = (int)b;
        if (post >= 0 && post < (int)p.outposts.size() && slot >= 0 && slot < Trade::GOODS)
            p.outposts[post].stock[slot] = (int)c;
        if (app.tradePost == post && planet == app.dominantIdx) pushTrade();
        break;
    }
    }
}

// Ore just uncovered (p.ores from `before` on): a glint of sparks in its
// color, and a line in the pickup feed.
static void oreFound(const Planet& p, size_t before) {
    for (size_t i = before; i < p.ores.size(); i++) {
        const Planet::Ore& o = p.ores[i];
        float col[3];
        Deposits::color(p, o.kind, col);
        Vec2 c = Deposits::center(p, o);
        for (int k = 0; k < 8; k++) {
            float ang = fxRand() * 360.0f, sp = 0.8f + fxRand() * 1.8f;
            spawnParticle(c + Vec2(cosd(ang), sind(ang)) * (o.size * 0.5f), Vec2(cosd(ang) * sp, sind(ang) * sp),
                          0.45f + fxRand() * 0.35f, 1.6f + fxRand() * 1.2f, col, 0);
        }
        int item = resourceItem(p, Deposits::yield(o).resource);
        EM_ASM({ if (window.notifyFind) window.notifyFind($0); }, item);
    }
}

// The fine dig layer's window was just rebuilt around the player: mirror it
// to the GPU, and show the ore already lying in the walls it now covers.
static void carveRefocused(Planet& p) {
    uploadCarveTexture();
    Deposits::scanWindow(p);
}

// The beam held on a clump of ore it cannot take (updateLaser): it heats —
// the beam ends on it, throwing sparks, then embers and smoke as it reddens
// — and after Deposits::burnSeconds it burns away, pocket and all. Nothing
// is collected. (The user, 2026-11-19: "we should make it so the minerals
// turn red and can be destroyed by the cutting laser but it takes longer. So
// people can destroy gold if they really want to instead of mining it.")
static void burnOre(Planet& p, int idx, float dt, Vec2 tool) {
    Planet::Ore& o = p.ores[idx];
    app.burnOre = idx;
    Vec2 mid = Deposits::center(p, o);
    Vec2 toTool = (tool - mid).normalize();
    Vec2 face = mid + toTool * (o.size * 0.95f);
    app.laserEnd = face;
    app.laserHit = true;
    o.heat += dt / Deposits::burnSeconds(o.kind);
    float heat = o.heat < 1.0f ? o.heat : 1.0f;

    float col[3];
    Deposits::color(p, o.kind, col);
    static const float ember[3] = {1.0f, 0.48f, 0.14f};
    static const float red[3] = {1.0f, 0.22f, 0.08f};
    static const float smoke[3] = {0.16f, 0.15f, 0.15f};
    Vec2 up = (mid - p.center).normalize();
    float back = atan2d(toTool.y, toTool.x);
    float rate = dt * 60.0f;                 // per-frame chances, at 60 Hz
    // Sparks in the ore's own color while it is cold, giving way to embers
    // that fall, redder and more of them the hotter it gets.
    if (fxRand() < (0.35f - 0.25f * heat) * rate) {
        float ang = back + (fxRand() - 0.5f) * 130.0f, sp = 2.0f + fxRand() * 3.0f;
        spawnParticle(face, Vec2(cosd(ang) * sp, sind(ang) * sp), 0.22f + fxRand() * 0.25f,
                      1.5f + fxRand() * 1.2f, col, 0);
    }
    if (fxRand() < (0.06f + 0.34f * heat) * rate) {
        float ang = fxRand() * 360.0f, sp = 0.8f + fxRand() * (1.6f + 1.8f * heat);
        Vec2 off(cosd(ang) * o.size * 0.7f, sind(ang) * o.size * 0.7f);
        spawnParticle(mid + off, Vec2(cosd(ang) * sp, sind(ang) * sp) + up * 0.6f, 0.5f + fxRand() * 0.6f,
                      1.3f + fxRand() * 1.4f, fxRand() < heat ? red : ember, 2);
    }
    if (heat > 0.25f && fxRand() < 0.07f * heat * rate) {
        Vec2 drift = up * (0.5f + fxRand() * 0.5f) + Vec2((fxRand() - 0.5f) * 0.5f, (fxRand() - 0.5f) * 0.5f);
        spawnParticle(mid + up * (o.size * 0.6f), drift, 0.9f + fxRand() * 0.6f, 3.0f + fxRand() * 2.5f, smoke, 3);
    }
    if (o.heat < 1.0f) return;

    // Gone: a burst of embers, cinders of what it was, smoke, and scorched
    // rock where it sat.
    const float cinder[3] = {col[0] * 0.22f, col[1] * 0.20f, col[2] * 0.20f};
    static const float flash[3] = {1.0f, 0.86f, 0.55f};
    float rad = o.size;
    for (int i = 0; i < 16; i++) {
        float ang = fxRand() * 360.0f, sp = 1.5f + fxRand() * 4.0f;
        Vec2 off(cosd(ang) * o.size * 0.5f * fxRand(), sind(ang) * o.size * 0.5f * fxRand());
        spawnParticle(mid + off, Vec2(cosd(ang) * sp, sind(ang) * sp) + up * 1.0f, 0.6f + fxRand() * 0.7f,
                      1.5f + fxRand() * 1.8f, i % 3 == 0 ? red : ember, 2);
    }
    for (int i = 0; i < 8; i++) {
        float ang = fxRand() * 360.0f, sp = 0.8f + fxRand() * 2.0f;
        Vec2 off(cosd(ang) * rad * 0.6f * fxRand(), sind(ang) * rad * 0.6f * fxRand());
        spawnParticle(mid + off, Vec2(cosd(ang) * sp, sind(ang) * sp), 0.5f + fxRand() * 0.5f,
                      1.8f + fxRand() * 1.8f, cinder, 2);
    }
    for (int i = 0; i < 10; i++) {
        float ang = fxRand() * 360.0f, sp = 4.0f + fxRand() * 5.0f;
        spawnParticle(mid + Vec2(cosd(ang), sind(ang)) * (rad * 0.5f), Vec2(cosd(ang) * sp, sind(ang) * sp),
                      0.16f + fxRand() * 0.18f, 1.6f + fxRand() * 1.4f, flash, 0);
    }
    for (int i = 0; i < 3; i++) {
        float ang = fxRand() * 360.0f;
        Vec2 drift = up * (0.5f + fxRand() * 0.6f) + Vec2((fxRand() - 0.5f) * 0.8f, (fxRand() - 0.5f) * 0.8f);
        spawnParticle(mid + Vec2(cosd(ang), sind(ang)) * (rad * 0.7f), drift, 1.0f + fxRand() * 0.7f,
                      3.0f + fxRand() * 2.5f, smoke, 3);
    }
    App::Burn& b = app.burns[app.burnNext];
    app.burnNext = (app.burnNext + 1) % App::MAX_BURNS;
    b.local = o.local;
    b.heat = 1.0f;
    b.radius = (o.size + Deposits::POCKET) * 1.3f;
    EM_ASM({ if (window.notifyLost) window.notifyLost($0); }, resourceItem(p, Deposits::yield(o).resource));
    Net::op(4, app.dominantIdx, (double)o.id);
    // Its pocket is burnt out of the rock, which can show the next clump of
    // the vein. (That can add to p.ores: `o` is not used past here.)
    size_t known = p.ores.size();
    uploadCarveRegion(Deposits::extract(p, idx));
    oreFound(p, known);
    app.burnOre = -1;
}

// What the beam would collect at a point: something growing on the
// ground strip, something growing in a cave, or ore that digging has uncovered
// (at most one of them: underground that is what you are aiming at, out on
// the surface a plant comes first; ore is in the wall, behind anything
// growing there).
struct LaserPick {
    int plant = -1, prop = -1, ore = -1;
    bool any() const { return plant >= 0 || prop >= 0 || ore >= 0; }
};
static LaserPick laserPick(const Planet& p, const NearField::Frame& f, const CaveField::Frame& cf,
                           Vec2 cursor, float slack) {
    const Astronaut& a = app.astronaut;
    LaserPick k;
    k.plant = NearField::pick(p, f, cursor, a.pos, LASER_RANGE, slack);
    Vec2 eye = a.pos + (a.pos - p.center).normalize() * 16.0f;
    k.prop = CaveField::pick(p, cf, cursor, a.pos, eye, LASER_RANGE, slack);
    k.ore = Deposits::pick(p, cf, cursor, a.pos, eye, LASER_RANGE, slack);
    if (k.ore >= 0) k.prop = -1;
    if ((k.prop >= 0 || k.ore >= 0) && k.plant >= 0) {
        if (app.inHole < 0.5f) k.prop = k.ore = -1;
        else k.plant = -1;
    }
    return k;
}

// ---- The touch pad's aim stick ----------------------------------------------
// A phone's right thumb stick points the hand tool. Only its direction
// counts: pushed a little it aims (a mark shows what the tool would reach),
// pushed past AIM_FIRE it fires. Each frame that becomes a pointer of the
// game's own — a point on the screen and a button, put where a mouse would
// be — so the tools read one mouse whichever way they are aimed:
//   blade   a cut that way as the stick goes over, and another as each ends;
//   beam    the nearest thing to collect along that line, the line a little
//           wider the farther out it goes — or, with nothing there, the beam
//           at its full digging reach (a direction close to level or plumb
//           is pulled onto it: a tunnel wants a level beam).
static constexpr int DIRT_MAX = 100;                // loads of dirt carried, at most (updateBuild)
static constexpr float BUILD_RADIUS = 12.0f;        // a ball of dirt (a bite is 20, but only 3 deep)
static constexpr float BUILD_INTERVAL = 0.07f;      // seconds between balls while held
static constexpr float GLOB_SPEED = 380.0f;         // units a second, cement in flight (the reach in a third of a second)
static constexpr float AIM_DEAD = 0.14f;           // the stick's dead middle (of its travel)
static constexpr float AIM_FIRE = 0.58f;           // pushed this far, the tool fires
static constexpr float AIM_SNAP = 9.0f;            // degrees: the digging's pull toward level and plumb

static void updateAimStick(float time, bool live) {
    Astronaut& a = app.astronaut;
    float sx = Input::aimX(), sy = Input::aimY();
    float m = sqrtf(sx * sx + sy * sy);
    bool held = live && app.spacewalking && Input::aimHeld() && m > AIM_DEAD && !app.mapMode && app.tradePost < 0;
    if (!held) {
        // Let go: the pointer goes with it (no brackets left where it was).
        if (app.aimStick) Input::setPointer(-1.0f, -1.0f, false);
        app.aimStick = app.aimFiring = false;
        return;
    }
    const Planet& p = dominantPlanet();
    Vec2 up = (a.pos - p.center).normalize(), right(-up.y, up.x);
    Vec2 drop = up * NearField::WALK_DROP;      // (the figure is drawn that far below where it stands)
    // The stick's direction on screen, in the world.
    Vec2 dir = (screenToWorld(sx / m * 100.0f, sy / m * 100.0f) - screenToWorld(0.0f, 0.0f)).normalize();
    bool fire = m > (app.aimFiring ? AIM_FIRE - 0.12f : AIM_FIRE);

    // Where the tool is, as drawn; where the pointer goes; where the mark goes.
    Vec2 origin, cursor, mark;
    if (app.placing) {
        // A room in hand: the stick says where from you it goes.
        origin = a.pos + up * Astronaut::BODY_UP - drop;
        cursor = mark = origin + dir * 96.0f;
    } else if (app.building) {
        // Dirt in hand: it goes against the first ground that way (the open
        // space just short of it), or as far as it reaches; but never nearer
        // than a stride, so a heap does not creep back at you as it grows
        // (ground that near: the ring on it, and buildSpot puts the ball on
        // its surface, or nowhere when it is deep in).
        Vec2 from = a.pos + up * (CUT_RADIUS - Astronaut::FOOT_R);      // (as buildSpot has it)
        origin = from - drop;
        const float NEAR = 40.0f;
        float last = NEAR;
        for (float t = NEAR; t <= CUT_REACH; t += 2.0f) {
            if (p.rockAt(from + dir * t) > -BUILD_RADIUS * 0.35f) break;
            last = t;
        }
        cursor = mark = origin + dir * last;
    } else if (app.toolMode == TOOL_SWORD) {
        origin = a.pos + up * Astronaut::BODY_UP - drop;
        cursor = mark = origin + dir * SWORD_REACH;
        // Held over: cut again as each cut ends.
        if (fire && app.aimFiring && app.swordT < 0.0f) Input::click();
    } else {
        // Something to collect that way comes first. Underground the line to
        // it leaves the eye and stops at the first rock; on the surface it
        // runs from where you stand (as updateLaser has it).
        bool under = app.inHole >= 0.5f, found = false;
        origin = under ? a.pos + up * 16.0f - drop : a.pos;
        NearField::Frame f = nearFrame(time);
        CaveField::Frame cf = caveFrame(time);
        float wall = -1.0f;
        for (float t = 8.0f; t <= LASER_RANGE; t += 5.0f) {
            Vec2 q = origin + dir * t;
            Vec2 qs = worldToScreen(q);
            if (qs.x < 0.0f || qs.y < 0.0f || qs.x > app.width || qs.y > app.height) break;   // out of sight
            LaserPick k = laserPick(p, f, cf, q, 4.0f + 0.09f * t);
            if (k.any()) {
                cursor = mark = k.ore >= 0 ? Deposits::center(p, p.ores[k.ore])
                              : k.prop >= 0 ? CaveField::center(p, p.caveProps[k.prop])
                                            : NearField::center(p, p.harvest[k.plant]);
                found = true;
                break;
            }
            // (A little way into the wall: ore sits in it.)
            if (under && p.rockAt(q + drop) > 0.5f) {
                if (wall < 0.0f) wall = t;
                else if (t > wall + 16.0f) break;
            }
        }
        if (!found) {
            // Nothing: the beam digs that way, at its full reach.
            float ang = atan2d(dir.dot(up), dir.dot(right));
            float square = roundf(ang / 90.0f) * 90.0f;
            if (fabsf(ang - square) < AIM_SNAP) dir = right * cosd(square) + up * sind(square);
            Vec2 from = a.pos + up * (CUT_RADIUS - Astronaut::FOOT_R);      // (as updateLaser has it)
            origin = from - drop;
            cursor = mark = origin + dir * CUT_REACH;
            // The mark: the first rock the beam would bite.
            for (float t = 2.0f; t <= CUT_REACH; t += 2.0f) {
                if (p.rockAt(from + dir * t) > -0.5f) { mark = origin + dir * t; break; }
            }
        }
    }
    // Keep the pointer on the screen (off it, it is no pointer at all): pull
    // it back along the tool's line.
    Vec2 os = worldToScreen(origin), cs = worldToScreen(cursor);
    float keep = 1.0f;
    auto fit = [&](float o, float c, float lo, float hi) {
        if (c < lo && o > lo) keep = std::min(keep, (o - lo) / (o - c));
        if (c > hi && o < hi) keep = std::min(keep, (hi - o) / (c - o));
    };
    fit(os.x, cs.x, 2.0f, app.width - 2.0f);
    fit(os.y, cs.y, 2.0f, app.height - 2.0f);
    cs = os + (cs - os) * keep;
    Input::setPointer(std::max(0.0f, cs.x), std::max(0.0f, cs.y), fire);
    app.aimStick = true;
    app.aimFiring = fire;
    app.aimDir = dir;
    app.aimMark = mark;
}

// Aim, collect, dig. Runs after the astronaut has moved this frame.
//
// One tool, the beam, does both jobs (the user, 2026-12-06: "Let's combine
// the collector and the drill so both functions are done by that"). What the
// pointer is on says which:
//   - something to collect (a plant, something growing in a cave, ore
//     showing in the rock: whatever the brackets are round): it takes it;
//   - bare ground: it digs, and takes the ore it comes to on the way.
// A press that starts on something to collect only collects, to the end of
// the press (App::beamPress): the ground under a plant is not dug out the
// moment the plant is gone. Digging is what heats the beam; overheated, it
// still collects.
// Ore the beam cannot take (gold, before Collector II; anything, into a full
// pack) is rock to it: it digs up to the clump and, held there, burns it
// away (burnOre) — so nothing it cannot take can wall you in. Not at once:
// it rests on the clump for BURN_WAIT first, saying what it is about to do
// (with one tool, holding the beam on gold is what anyone does first).
// ============================================================================
// Building with dirt (the user, 2026-12-08: "figure out a way to build stuff.
// Could we make structures with dirt just like how we're cutting through the
// terrain?"). Every bite the beam digs gives a load of dirt (app.dirt, up to
// DIRT_MAX); with Dirt in hand (the item bar's last slot) the fire button
// puts it back, a ball a load, where the pointer is (CarveMap: Fill):
//   - into open space within the beam's reach (further, and it goes as far
//     as the beam reaches that way);
//   - against ground or dirt already there, so things are built up from the
//     ground and out from a wall, not hung in the air;
//   - pointed just INTO ground or dirt, onto its surface there (pushed out
//     the nearest way), so a held button keeps a wall or a heap growing
//     under the pointer as it moves (deeper in, nothing: it stays where you
//     point, never creeping toward you);
//   - never into you, onto the ship, or on a trading post's paving.
// What is built is ground like any other: you stand on it, the beam digs it
// (and gets the dirt back), water stays out of it, and the others online see
// it (Net::FILL).
// ============================================================================

static void gainDirt() {
    if (app.dirt < DIRT_MAX) app.dirt++;
    if (!app.dirtEver) {
        app.dirtEver = true;
        notice("The beam keeps the dirt it digs: Cement, on the bar (6), sprays it back as cement to build with");
    }
}

// Where a ball would go for the pointer at `cursor` (a world point as drawn),
// as the true point (CarveMap's), and whether it can; `why` says why not.
struct BuildSpot { Vec2 at; bool ok = false; const char* why = nullptr; };
static BuildSpot buildSpot(const Planet& p, Vec2 cursor) {
    const Astronaut& a = app.astronaut;
    Vec2 up = (a.pos - p.center).normalize();
    Vec2 origin = a.pos + up * (CUT_RADIUS - Astronaut::FOOT_R);     // (as the beam's)
    Vec2 want = cursor + up * NearField::WALK_DROP;                    // the point the pointer stands for
    Vec2 d = want - origin;
    float len = d.length();
    if (len > CUT_REACH) want = origin + d * (CUT_REACH / len);
    BuildSpot s;
    float here = p.rockAt(want);
    if (here > -BUILD_RADIUS * 0.5f) {
        // Into the ground: out onto its surface, the nearest way (down the
        // distance field). Deeper than a ball, and it is just ground.
        s.at = want;
        if (here > BUILD_RADIUS * 0.75f) return s;
        Vec2 pointer = want;
        float pointerHere = here;
        for (int k = 0; k < 24 && here > -BUILD_RADIUS * 0.5f; k++) {
            const float e = 1.5f;
            Vec2 g(p.rockAt(want + Vec2(e, 0.0f)) - p.rockAt(want - Vec2(e, 0.0f)),
                   p.rockAt(want + Vec2(0.0f, e)) - p.rockAt(want - Vec2(0.0f, e)));
            float gl = g.length();
            if (gl < 1e-4f) return s;
            want = want - g * (std::max(1.0f, here + BUILD_RADIUS * 0.5f) / gl);
            here = p.rockAt(want);
        }
        // Not back toward you: where the nearest way out is your side of it,
        // out over the top instead (a heap held at grows up, not at you).
        if ((want - origin).length() < (pointer - origin).length() - BUILD_RADIUS * 0.5f) {
            Vec2 pu = (pointer - p.center).normalize();
            want = pointer;
            here = pointerHere;
            for (int k = 0; k < 30 && here > -BUILD_RADIUS * 0.5f; k++) {
                want = want + pu * 1.5f;
                here = p.rockAt(want);
            }
        }
        if (here > -BUILD_RADIUS * 0.5f) return s;
    }
    s.at = want;
    if (here < -(BUILD_RADIUS + 4.0f)) { s.why = "Cement goes against the ground or other cement"; return s; }
    // Not into whoever is building: their body, feet to head.
    Vec2 foot = a.pos, head = a.pos + up * 30.0f, fh = head - foot;
    float t = std::clamp((want - foot).dot(fh) / fh.dot(fh), 0.0f, 1.0f);
    if ((want - (foot + fh * t)).length() < BUILD_RADIUS + Astronaut::BODY_R + 1.0f) { s.why = "Not on yourself"; return s; }
    if (dist(want.x, want.y, app.lander.pos.x, app.lander.pos.y) < 90.0f) { s.why = "Not on the ship"; return s; }
    if (Outposts::blocksDig(p, want, BUILD_RADIUS)) { s.why = "Not on the paving round a trading post"; return s; }
    // Not inside a module (over one, against one, in its doorway from outside: yes).
    for (const Planet::Room& room : p.rooms)
        if (room.holds(want - p.center)) { s.why = "Not inside a module"; return s; }
    s.ok = true;
    return s;
}

static void updateBuild(float dt) {
    Astronaut& a = app.astronaut;
    app.buildShow = false;
    app.buildNoticeIn -= dt;
    if (!app.building) { app.buildTimer = 0.0f; return; }
    if (!app.spacewalking || app.placing) { app.building = false; return; }
    float mx = Input::getMouseX(), my = Input::getMouseY();
    if (mx < 0.0f || app.mapMode || app.tradePost >= 0 || gifting() || app.dominantIdx != app.activeFieldIdx) return;
    Planet& p = dominantPlanet();
    if (!p.carve.ready()) return;
    Vec2 up = (a.pos - p.center).normalize();
    Vec2 drop = up * NearField::WALK_DROP;
    BuildSpot s = buildSpot(p, screenToWorld(mx, my));
    app.buildShow = true;
    app.buildAt = s.at - drop;
    app.buildOk = s.ok && app.dirt > 0;
    app.buildWhy = s.why ? s.why : "";
    // The tool comes up and points at the spot.
    a.aiming = true;
    a.aimWorld = app.buildAt;
    float side = (app.buildAt - a.pos).dot(Vec2(-up.y, up.x));
    if (fabsf(side) > 3.0f) a.facing = side > 0.0f ? 1 : -1;
    if (!Input::isMouseDown()) { app.buildTimer = BUILD_INTERVAL; return; }   // (a press puts one down at once)
    auto say = [&](const char* why) {
        if (!why || app.buildNoticeIn > 0.0f) return;
        notice(why);
        app.buildNoticeIn = 3.0f;
    };
    if (app.dirt <= 0) { say("No cement left: dig with the beam (1), a load a bite"); return; }
    if (!s.ok) { say(s.why); return; }
    app.buildTimer += dt;
    if (app.buildTimer < BUILD_INTERVAL) return;
    app.buildTimer = 0.0f;
    // Fire a glob of it from the nozzle (the user, 2026-12-08: "Can we make
    // it spray our like a cement gun?"). It sets where it lands: at the ring,
    // or on whatever it hits first on the way (updateGlobs).
    Vec2 nozzle = a.muzzleWorld + drop;                      // (drawn there; true point this much higher)
    if ((nozzle - a.pos).length() > 60.0f) nozzle = a.pos + up * (CUT_RADIUS - Astronaut::FOOT_R);
    Vec2 d = s.at - nozzle;
    float len = d.length();
    if (len < 1.0f) return;
    App::Glob g;
    g.planet = app.dominantIdx;
    g.local = nozzle - p.center;
    g.dir = d * (1.0f / len);
    g.target = s.at - p.center;
    g.left = len;
    g.age = 0.0f;
    app.globs.push_back(g);
    app.dirt--;
    // A spit of spray at the nozzle.
    const float grey[3] = {0.78f, 0.78f, 0.75f};
    for (int i = 0; i < 2; i++) {
        float spread = (fxRand() - 0.5f) * 0.5f, sp = 3.0f + fxRand() * 3.0f;
        Vec2 v = (g.dir + Vec2(-g.dir.y, g.dir.x) * spread) * sp;
        spawnParticle(a.muzzleWorld, v, 0.12f + fxRand() * 0.12f, 1.0f + fxRand() * 1.0f, grey, 7);
    }
}

// Cement in flight: on along its line until it reaches the ring's spot (so
// it sets just where the ring said), or meets the ground on the way; there a
// ball of it sets. It flies over cement: stopped by the first it met, a heap
// grew back toward whoever sprayed it, and a wall would not climb after the
// pointer. (if it still may:
// not on you, the ship or the paving, or it is lost and its load comes back).
static void updateGlobs(float dt) {
    for (size_t k = 0; k < app.globs.size();) {
        App::Glob& g = app.globs[k];
        g.age += dt;
        if (g.planet != app.dominantIdx || g.planet != app.activeFieldIdx || g.age > 1.0f) {
            app.globs.erase(app.globs.begin() + k);
            continue;
        }
        Planet& p = app.planets[g.planet];
        float step = GLOB_SPEED * dt;
        bool land = false;
        Vec2 at = g.local;
        // (In steps short enough not to pass through a thin wall.)
        for (float t = 0.0f; t < step; t += 3.0f) {
            float h = std::min(3.0f, step - t);
            if (g.left <= h) { at = g.target; land = true; break; }
            at = at + g.dir * h;
            g.left -= h;
            if (g.age > 0.02f) {
                Vec2 q = p.center + at;
                float rock = p.rockAt(q);
                if (rock > -BUILD_RADIUS * 0.5f) {
                    bool cement = p.builtAt(q) >= rock - 0.01f;     // (what is there is built, not ground)
                    if (!cement) { land = true; break; }
                }
            }
        }
        g.local = at;
        if (!land) { k++; continue; }
        Vec2 w = p.center + at;
        Vec2 up = (w - p.center).normalize();
        Vec2 drawn = w - up * NearField::WALK_DROP;
        const Astronaut& a = app.astronaut;
        Vec2 aup = (a.pos - p.center).normalize();
        Vec2 foot = a.pos, fh = aup * 30.0f;
        float tt = std::clamp((w - foot).dot(fh) / fh.dot(fh), 0.0f, 1.0f);
        bool ok = (w - (foot + fh * tt)).length() >= BUILD_RADIUS + Astronaut::BODY_R + 1.0f &&
                  dist(w.x, w.y, app.lander.pos.x, app.lander.pos.y) >= 90.0f &&
                  !Outposts::blocksDig(p, w, BUILD_RADIUS) &&
                  p.rockAt(w) > -(BUILD_RADIUS + 4.0f);
        if (ok) {
            CarveMap::Rect rc = p.fill(w, BUILD_RADIUS);
            if (!rc.empty()) uploadCarveRegion(rc);
            // What grew where it lands is buried (as a bite uproots it).
            NearField::Frame f = nearFrame(0.0f);
            NearField::uproot(p, f, w, BUILD_RADIUS);
        } else if (app.dirt < DIRT_MAX) {
            app.dirt++;
        }
        // A splat of grey where it lands.
        const float grey[3] = {0.72f, 0.72f, 0.69f};
        for (int i = 0; i < 4; i++) {
            Vec2 back = g.dir * -1.0f;
            float spread = (fxRand() - 0.5f) * 2.2f, sp = 0.8f + fxRand() * 1.8f;
            Vec2 v = (back + Vec2(-back.y, back.x) * spread).normalize() * sp;
            spawnParticle(drawn + v * 3.0f, v, 0.25f + fxRand() * 0.3f, 1.4f + fxRand() * 1.6f, grey, 7);
        }
        app.globs.erase(app.globs.begin() + k);
    }
}

static void updateLaser(float dt, float time) {
    Astronaut& a = app.astronaut;
    Planet& p = dominantPlanet();
    app.laserOn = false;
    app.laserCutting = false;
    app.laserTarget = -1;
    app.hoverTarget = -1;
    app.laserProp = -1;
    app.hoverProp = -1;
    app.laserOre = -1;
    app.hoverOre = -1;
    app.burnOre = -1;
    a.aiming = false;
    // The cutter cools a moment after it last cut; overheated, it stays
    // locked until it is cold again.
    app.cutWarm += dt;
    if (app.cutHeat > 0.0f && (app.cutWarm > CUT_COOL_DELAY || app.cutOverheat)) {
        app.cutHeat = std::max(0.0f, app.cutHeat - dt / (Trade::cutterCool(app.upgrades[Trade::Cutter]) *
                                                         (wears(Charm::COOLANT) ? Charm::COOL_TIME : 1.0f)));
        if (app.cutOverheat && app.cutHeat <= 0.0f) { app.cutOverheat = false; app.hotExplained = true; }
    }
    // A room in hand: the pointer is showing where it goes (updatePlacing).
    // The sword is out (or still mid-swing): no laser, no target brackets.
    auto letGo = [&]() { app.cutTimer = 0.0f; app.beamPress = 0; app.beamOre = app.restOre = -1; app.restFor = 0.0f; };
    if (app.placing || app.building || app.toolMode == TOOL_SWORD || a.swing >= 0.0f) { letGo(); return; }
    float mx = Input::getMouseX(), my = Input::getMouseY();
    // (Not while the trade panel is up: the mouse is busy with that.)
    if (!app.spacewalking || mx < 0.0f || app.mapMode || app.tradePost >= 0 || gifting()) { letGo(); return; }

    NearField::Frame f = nearFrame(time);
    Vec2 cursor = screenToWorld(mx, my);
    float slack = 7.0f / app.view.scale;                 // a few pixels of forgiveness
    LaserPick k = laserPick(p, f, caveFrame(time), cursor, slack);
    app.hoverTarget = k.plant;
    app.hoverProp = k.prop;
    app.hoverOre = k.ore;
    if (!Input::isMouseDown()) {
        letGo();
        // The aim stick, pushed only a little: the tool comes up and points.
        if (app.aimStick) {
            Vec2 upv = (a.pos - p.center).normalize();
            a.aiming = true;
            a.aimWorld = app.aimMark;
            float side = (app.aimMark - a.pos).dot(Vec2(-upv.y, upv.x));
            if (fabsf(side) > 3.0f) a.facing = side > 0.0f ? 1 : -1;
        }
        return;
    }

    // Where the beam leaves the tool when it digs, as drawn.
    auto cutterMouth = [&]() {
        Vec2 u = (a.pos - p.center).normalize();
        return a.pos + u * (CUT_RADIUS - Astronaut::FOOT_R - NearField::WALK_DROP);
    };
    static const float steam[3] = {0.62f, 0.64f, 0.68f};
    // Too hot to dig: the tool comes up, hisses, and does nothing.
    auto hiss = [&]() {
        app.laserOn = false;
        a.aiming = true;
        a.aimWorld = cursor;
        app.cutTimer = 0.0f;
        if (fxRand() < dt * 8.0f) {
            Vec2 u = (a.pos - p.center).normalize();
            spawnParticle(cutterMouth(), u * (0.4f + fxRand() * 0.5f) + Vec2((fxRand() - 0.5f) * 0.6f, (fxRand() - 0.5f) * 0.6f),
                          0.7f + fxRand() * 0.5f, 2.0f + fxRand() * 2.0f, steam, 3);
        }
        // (Said once, the first time. After that the steam, and the tool bar's
        // "Cooling" and its heat bar, say it: the user, 2026-11-30, found a
        // line in mid-screen at every overheat annoying.)
        if (!app.hotExplained && app.hotNoticeIn <= 0.0f) {
            notice(app.upgrades[Trade::Cutter] < 1 ? "The beam is too hot to dig: it is cooling down. Drill beam I from a trader digs longer and cools faster"
                                                   : "The beam is too hot to dig: it is cooling down");
            app.hotNoticeIn = 3.0f;
        }
    };
    // Each bite (or the same time spent burning ore) heats the beam; a
    // full burst overheats it.
    auto heatUp = [&](float bites) {
        int burst = Trade::cutterBurst(app.upgrades[Trade::Cutter]);
        if (burst <= 0) return;
        // (The task line's dig step: done once Drill beam I has dug a while.)
        if (app.upgrades[Trade::Cutter] >= 1 && !(app.flags & App::F_DUG)) {
            static float dug = 0.0f;
            dug += bites;
            if (dug >= DIG_STEP_BITES) app.flags |= App::F_DUG;
        }
        app.cutWarm = 0.0f;
        app.cutHeat += bites / (float)burst * (wears(Charm::COOLANT) ? Charm::COOL_HEAT : 1.0f);
        if (app.cutHeat < 1.0f) return;
        app.cutHeat = 1.0f;
        app.cutOverheat = true;
        app.cutTimer = 0.0f;
        if (!app.hotExplained) {
            notice(app.upgrades[Trade::Cutter] < 1
                       ? "The beam overheated from digging: it cools in a few seconds. Drill beam I from a trader digs longer and cools faster"
                       : "The beam overheated from digging: it cools in a few seconds. Short bursts keep it cool");
            app.hotNoticeIn = 3.0f;
        }
        Vec2 u = (a.pos - p.center).normalize();
        for (int i = 0; i < 7; i++)
            spawnParticle(cutterMouth(), u * (0.6f + fxRand() * 0.9f) + Vec2((fxRand() - 0.5f) * 1.4f, (fxRand() - 0.5f) * 1.4f),
                          0.8f + fxRand() * 0.6f, 2.5f + fxRand() * 2.5f, steam, 3);
    };

    app.laserOn = true;
    a.aiming = true;
    static const float sparkCol[3] = {1.0f, 0.78f, 0.50f};
    // The tool upgrades the traders sell: Collector makes it take things
    // faster, Drill beam makes it bite more often.
    const float mineDt = dt * Trade::laserScale(app.upgrades[Trade::Laser]);
    // What it cannot take (decisions 6 and 4): nothing goes into a full
    // pack, and the stock collector cannot work gold. 0 = it can, 1 = gold
    // is too hard, 2 = the pack is full; sayWhy says so (`burn`: 1 = the
    // beam is resting on the clump and about to burn it, 2 = it is burning).
    auto cannotTake = [&](bool gold) {
        if (gold && !Trade::laserMinesGold(app.upgrades[Trade::Laser])) return 1;
        return packRoom() <= 0 ? 2 : 0;
    };
    auto sayWhy = [&](int why, int burn) {
        if (why == 1)
            notice(burn == 2 ? "Gold is too hard for this beam, so it is burning it away: let go to keep it for Collector II"
                   : burn == 1 ? "Gold is too hard for this beam: Collector II takes it. Keep the beam on it and it burns away"
                               : "Gold is too hard for this beam: Collector II takes it");
        else if (why == 2)
            notice(burn == 2 ? "The pack is full, so the beam is burning this away: let go to keep it"
                   : burn == 1 ? "The pack is full: keep the beam on this and it burns away"
                   : atShip() ? "The pack is full: open it (Tab) and store things in the hold"
                              : "The pack is full: take it to the ship or sell it");
    };
    auto canTake = [&](bool gold) {
        int why = cannotTake(gold);
        sayWhy(why, 0);
        return why == 0;
    };
    const float cutInterval = CUT_INTERVAL / Trade::cutterScale(app.upgrades[Trade::Cutter]);
    // Taking a clump of ore out, a piece at a time: the beam works the next
    // piece until it comes loose and flies to the player, then moves on to
    // the one after.
    auto mineOre = [&](int idx) {
        Planet::Ore& o = p.ores[idx];
        app.laserOre = app.beamOre = idx;
        int had = Deposits::taken(o);
        app.laserEnd = Deposits::pieceCenter(p, o, had);
        app.laserDepth = -6.0f;
        app.laserHit = true;
        if (canTake(o.kind == Planet::Ore::Gold)) o.hp -= mineDt / Deposits::toughness(o.kind);
        int got = Deposits::taken(o);
        float col[3];
        Deposits::color(p, o.kind, col);
        const float pale[3] = {0.5f + 0.5f * col[0], 0.5f + 0.5f * col[1], 0.5f + 0.5f * col[2]};
        int item = resourceItem(p, Deposits::yield(o).resource);
        for (int k = had; k < got; k++) {
            addItem(item, 1);
            Vec2 at = Deposits::pieceCenter(p, o, k);
            // The piece itself, a few chips of it, and a flash where it was.
            for (int i = 0; i < 4; i++) {
                float ang = fxRand() * 360.0f, sp = i == 0 ? 1.0f + fxRand() : 1.5f + fxRand() * 3.0f;
                spawnParticle(at, Vec2(cosd(ang) * sp, sind(ang) * sp), 0.9f + fxRand() * 0.5f,
                              i == 0 ? o.size * 0.38f : 1.6f + fxRand() * 1.4f, col, 1);
            }
            for (int i = 0; i < 6; i++) {
                float ang = fxRand() * 360.0f, sp = 2.5f + fxRand() * 4.0f;
                spawnParticle(at, Vec2(cosd(ang) * sp, sind(ang) * sp), 0.16f + fxRand() * 0.2f,
                              1.6f + fxRand() * 1.6f, pale, 0);
            }
        }
        if (o.hp <= 0.0f) {
            // The last piece is out: what is left of the lump crumbles...
            float g[3];
            p.groundTone(Deposits::center(p, o), g);
            const float chip[3] = {g[0] * 0.8f, g[1] * 0.8f, g[2] * 0.8f};
            float rad = Deposits::radius(o);
            for (int i = 0; i < 9; i++) {
                float ang = fxRand() * 360.0f, sp = 0.8f + fxRand() * 2.2f;
                Vec2 off(cosd(ang) * rad * 0.7f * fxRand(), sind(ang) * rad * 0.7f * fxRand());
                spawnParticle(Deposits::center(p, o) + off, Vec2(cosd(ang) * sp, sind(ang) * sp),
                              0.45f + fxRand() * 0.45f, 1.8f + fxRand() * 2.0f, chip, 2);
            }
            // ...and its pocket is dug out of the rock, which shows the next
            // clump of the vein. (That can add to p.ores: `o` is not used past here.)
            size_t known = p.ores.size();
            Net::op(4, app.dominantIdx, (double)o.id);
            uploadCarveRegion(Deposits::extract(p, app.laserOre));
            oreFound(p, known);
            app.laserOre = -1;
        }
    };
    // Nothing to work: the beam goes where you point, up to its range.
    auto idleBeam = [&]() {
        if (app.inHole >= 0.5f) {
            // Underground it stops at the first rock on the way there — the
            // wall of the tunnel or cave you are in. (As for digging: what
            // the cursor points at is WALK_DROP above where it is drawn.)
            Vec2 upv = (a.pos - p.center).normalize();
            Vec2 drop = upv * NearField::WALK_DROP;
            Vec2 eye = a.pos + upv * 16.0f;
            Vec2 d = (cursor + drop) - eye;
            float len = d.length();
            float reach = len < LASER_RANGE ? len : LASER_RANGE;
            app.laserEnd = (len > 1e-3f ? eye + d * (reach / len) : eye) - drop;
            app.laserHit = false;
            app.laserDepth = 0.0f;
            for (float t = 6.0f; t <= reach; t += 3.0f) {
                Vec2 q = eye + d * (t / len);
                if (p.rockAt(q) > 0.5f) {
                    app.laserEnd = q - drop;
                    app.laserHit = true;
                    break;
                }
            }
        } else {
            // On the surface, below the terrain line it is hitting the ground
            // (in front of or behind the walking line — that's what the depth
            // is for).
            Vec2 d = cursor - a.pos;
            float len = d.length();
            if (len > LASER_RANGE) d = d * (LASER_RANGE / len);
            app.laserEnd = a.pos + d;
            float ang = atan2d(app.laserEnd.y - p.center.y, app.laserEnd.x - p.center.x);
            float drop = p.surfaceRadius(ang) - dist(app.laserEnd.x, app.laserEnd.y, p.center.x, p.center.y);
            app.laserHit = drop > 0.0f;
            float depth = NearField::depthAtDrop(drop);
            app.laserDepth = !app.laserHit ? 0.0f : (depth < -20.0f ? -20.0f : (depth > 80.0f ? 80.0f : depth));
        }
    };

    // Ore under the pointer that the beam cannot take is rock to it.
    int oreWhy = k.ore >= 0 ? cannotTake(p.ores[k.ore].kind == Planet::Ore::Gold) : 0;
    int oreAt = oreWhy ? -1 : k.ore;
    bool collects = oreAt >= 0 || k.prop >= 0 || k.plant >= 0;
    if (app.beamPress == 0) app.beamPress = collects ? 1 : 2;
    bool digging = false;
    if (oreAt >= 0) {
        mineOre(oreAt);
    } else if (app.hoverProp >= 0) {
        // Mining something in a cave.
        Planet::CaveProp& q = p.caveProps[app.hoverProp];
        app.laserProp = app.hoverProp;
        app.laserEnd = CaveField::center(p, q);
        app.laserDepth = q.front ? 10.0f : -6.0f;
        app.laserHit = true;
        if (canTake(q.kind == Planet::CaveProp::GoldVein)) q.hp -= mineDt / CaveField::toughness(q.kind);
        if (q.hp <= 0.0f) {
            NearField::Yield y = CaveField::yield(q);
            addItem(resourceItem(p, y.resource), y.amount);
            float col[3];
            CaveField::color(p, q.kind, col);
            int bits = 5 + y.amount * 2;
            for (int i = 0; i < bits; i++) {
                float ang = fxRand() * 360.0f, sp = 1.5f + fxRand() * 3.5f;
                Vec2 off(cosd(ang) * CaveField::radius(q) * 0.6f * fxRand(),
                         sind(ang) * CaveField::radius(q) * 0.6f * fxRand());
                spawnParticle(app.laserEnd + off, Vec2(cosd(ang) * sp, sind(ang) * sp),
                              0.9f + fxRand() * 0.5f, 2.2f + fxRand() * 1.8f, col, 1);
            }
            CaveField::mine(q);
            Net::op(3, app.dominantIdx, app.laserProp);
            app.laserProp = -1;
        }
    } else if (app.hoverTarget >= 0) {
        // Cutting something.
        Planet::Harvestable& h = p.harvest[app.hoverTarget];
        app.laserTarget = app.hoverTarget;
        app.laserEnd = NearField::center(p, h);
        app.laserDepth = h.depth;
        app.laserHit = true;
        if (canTake(false)) h.hp -= mineDt / NearField::toughness(p, h);
        if (h.hp <= 0.0f) {
            NearField::Yield y = NearField::yield(p, h);
            addItem(resourceItem(p, y.resource), y.amount);
            const float* col = NearField::color(p, h.kind);
            int bits = 5 + y.amount * 2;
            for (int i = 0; i < bits; i++) {
                float ang = fxRand() * 360.0f, sp = 1.5f + fxRand() * 3.5f;
                Vec2 off(cosd(ang) * NearField::radius(p, h) * 0.6f * fxRand(),
                         sind(ang) * NearField::radius(p, h) * 0.6f * fxRand());
                spawnParticle(app.laserEnd + off, Vec2(cosd(ang) * sp, sind(ang) * sp),
                              0.9f + fxRand() * 0.5f, 2.2f + fxRand() * 1.8f, col, 1);
            }
            NearField::harvest(p, h);
            Net::op(2, app.dominantIdx, app.laserTarget);
            app.laserTarget = -1;
        }
    } else if (app.beamPress == 1) {
        idleBeam();
    } else if (app.cutOverheat) {
        if (oreWhy) sayWhy(oreWhy, 0);
        hiss();
        return;
    } else {
        // ---- Digging ------------------------------------------------------
        // Things on the walking line are drawn WALK_DROP below where they
        // physically are (see the body shader), so what the cursor points at
        // is that far above it in the physical world: aim there. The beam runs
        // from the physical height of the tool toward it and bites the first
        // rock it meets, a little at a time. Each bite is a circle a bit over
        // one body-height across set almost entirely on the near side of the
        // rock face, so it shaves CUT_BITE off the surface with a rounded
        // profile: hold it and the hole deepens steadily under the beam. A
        // level beam leaves a tunnel whose floor is the floor you are standing
        // on, tall enough to walk in.
        digging = true;
        app.laserCutting = true;
        Vec2 up = (a.pos - p.center).normalize();
        Vec2 drop = up * NearField::WALK_DROP;
        Vec2 origin = a.pos + up * (CUT_RADIUS - Astronaut::FOOT_R);
        Vec2 d = (cursor + drop) - origin;
        float len = d.length();
        Vec2 dir = len > 1.0f ? d * (1.0f / len) : up * -1.0f;
        float reach = len + 12.0f < CUT_REACH ? len + 12.0f : CUT_REACH;
        float hitT = -1.0f;
        for (float t = 2.0f; t <= reach; t += 2.0f) {
            Vec2 q = origin + dir * t;
            if (p.rockAt(q) > -0.5f) { hitT = t; break; }
        }
        app.laserDepth = 0.0f;
        if (hitT < 0.0f) {
            app.laserEnd = origin + dir * (len < CUT_REACH ? len : CUT_REACH) - drop;
            app.laserHit = false;
            app.cutTimer = 0.0f;
        } else {
            Vec2 hit = origin + dir * hitT;
            Vec2 hitDrawn = hit - drop;            // where that shows on screen
            app.laserEnd = hitDrawn;
            app.laserHit = true;
            // Not under the ship: it stands on the terrain's outline, and
            // would be left hanging over the hole. Nor under a trading post,
            // for the same reason (and it would be rude).
            bool paved = Outposts::blocksDig(p, hit, CUT_RADIUS);
            // Nor under a nest of an infested world: its roots hold the ground.
            bool rooted = infestOn() && Infestation::blocksDig(p, hit, CUT_RADIUS);
            bool nearShip = dist(hit.x, hit.y, app.lander.pos.x, app.lander.pos.y) < 90.0f || paved || rooted;
            if (rooted && app.cutTimer > 0.4f && app.pavedNoticeIn <= 0.0f) {
                notice("The nest's roots hold the ground under it: cut the nest out with the blade");
                app.pavedNoticeIn = 4.0f;
            }
            // (Say why, now and then, while the beam is held on it — held,
            // not clicked: the beam is what is in your hand at a stall.)
            if (paved && app.cutTimer > 0.4f && app.pavedNoticeIn <= 0.0f) {
                notice("The ground round a trading post is paved: the beam won't dig through it");
                app.pavedNoticeIn = 4.0f;
            }
            Vec2 c = hit - dir * (CUT_RADIUS - CUT_BITE);
            // Ore stops the digging: a bite that would cut into a clump is
            // refused, and leaves it showing in the wall. The beam takes it
            // out instead, a piece at a time, then digs on. A clump it
            // cannot take it heats — red, then orange — until it burns away,
            // taking far longer than rock does.
            size_t known = p.ores.size();
            int ore = nearShip ? -1 : Deposits::blocking(p, c, CUT_RADIUS);
            oreFound(p, known);
            if (ore >= 0) {
                app.cutTimer = 0.0f;
                int why = cannotTake(p.ores[ore].kind == Planet::Ore::Gold);
                if (!why) {
                    app.laserCutting = false;
                    mineOre(ore);
                } else if (ore == app.beamOre) {
                    // (The clump this press was taking, and now the pack is
                    // full: it is left as it is. A new press burns it.)
                    app.laserCutting = false;
                    oreWhy = why;
                } else {
                    // One it cannot take: the beam rests on it a moment,
                    // saying so, and then starts to burn it.
                    if (ore != app.restOre) { app.restOre = ore; app.restFor = 0.0f; }
                    app.restFor += dt;
                    if (app.restFor < BURN_WAIT) {
                        app.laserCutting = false;
                        sayWhy(why, 1);
                    } else {
                        burnOre(p, ore, dt, a.pos);
                        heatUp(dt / cutInterval);
                        sayWhy(why, 2);
                    }
                    oreWhy = 0;
                }
            }
            app.cutTimer += dt;
            if (ore < 0 && app.cutTimer >= cutInterval && !nearShip) {
                app.cutTimer = 0.0f;
                bool wasDry = p.waterDepth(a.pos + up * 4.0f) <= 0.0f;
                app.floodedNow = 0;
                CarveMap::Rect rc = p.dig(c, CUT_RADIUS);
                if (!rc.empty()) {
                    uploadCarveRegion(rc);
                    heatUp(1.0f);
                    gainDirt();
                    // Cut through into water from a dry tunnel, and it comes
                    // in: far more space floods than the one bite opened. A
                    // rush of bubbles from the breach back along the tunnel.
                    if (wasDry && app.floodedNow > 500) {
                        for (int i = 0; i < 26; i++) {
                            float back = fxRand();
                            Vec2 at = hitDrawn + (a.pos - drop - hitDrawn) * back +
                                      Vec2((fxRand() - 0.5f) * 30.0f, (fxRand() - 0.5f) * 30.0f);
                            spawnBubble(p, at, 1.4f + fxRand() * 2.6f);
                        }
                    }
                    // A roof only a few units thick over the cut is not a roof:
                    // open it to the sky, rather than leave a sliver of ground
                    // that looks like air but holds you up.
                    Vec2 cUp = (c - p.center).normalize();
                    float cr = dist(c.x, c.y, p.center.x, p.center.y);
                    float roof = p.surfaceRadius(atan2d(cUp.y, cUp.x)) - (cr + CUT_RADIUS);
                    if (roof > 0.0f && roof < 12.0f) {
                        Vec2 lid = c + cUp * (roof + 6.0f);
                        if (Deposits::blocking(p, lid, CUT_RADIUS) < 0) {
                            uploadCarveRegion(p.dig(lid, CUT_RADIUS));
                            Deposits::revealNear(p, lid, CUT_RADIUS);
                        }
                    }
                    // Ore the bite has brought into view.
                    Deposits::revealNear(p, c, CUT_RADIUS);
                    oreFound(p, known);
                    // Anything growing on the ground that just went goes with it.
                    NearField::uproot(p, f, c, CUT_RADIUS + 4.0f);
                    // The rock around the bite stays hot for a moment.
                    App::Burn& b = app.burns[app.burnNext];
                    app.burnNext = (app.burnNext + 1) % App::MAX_BURNS;
                    b.local = hit - p.center;
                    b.heat = 1.0f;
                    b.radius = CUT_RADIUS * 1.3f;
                    // Rock chips, embers that fall, a little smoke. Near ore
                    // that is still hidden some of the chips glitter in its
                    // color — the closer, the more: you are on to something.
                    static const float ember[3] = {1.0f, 0.55f, 0.18f};
                    static const float smoke[3] = {0.16f, 0.15f, 0.15f};
                    Planet::Ore::Kind nearKind = Planet::Ore::Ferrite;
                    float near = Deposits::glitter(p, c, CUT_RADIUS, &nearKind);
                    float glint[3];
                    Deposits::color(p, nearKind, glint);
                    for (int i = 0; i < 2; i++) {
                        float ang = atan2d(-dir.y, -dir.x) + (fxRand() - 0.5f) * 110.0f;
                        float sp = 1.5f + fxRand() * 3.0f;
                        bool glitters = near > 0.0f && fxRand() < 0.08f + 0.6f * near;
                        spawnParticle(hitDrawn, Vec2(cosd(ang) * sp, sind(ang) * sp),
                                      0.35f + fxRand() * 0.35f, 2.0f + fxRand() * 1.6f,
                                      glitters ? glint : p.look.dirt, 0);
                    }
                    if (p.waterDepth(hit - dir * 6.0f) > 0.0f) {
                        // Under water nothing burns or smokes: the cut boils,
                        // and a string of bubbles goes up from it.
                        for (int i = 0; i < 2; i++)
                            spawnBubble(p, hitDrawn + Vec2((fxRand() - 0.5f) * 14.0f, (fxRand() - 0.5f) * 14.0f),
                                        1.2f + fxRand() * 1.8f);
                    } else {
                        for (int i = 0; i < 2; i++) {
                            float ang = atan2d(-dir.y, -dir.x) + (fxRand() - 0.5f) * 150.0f;
                            float sp = 1.0f + fxRand() * 2.6f;
                            spawnParticle(hitDrawn, Vec2(cosd(ang) * sp, sind(ang) * sp),
                                          0.55f + fxRand() * 0.55f, 1.4f + fxRand() * 1.3f, ember, 2);
                        }
                        if (app.cutBites % 3 == 0) {
                            Vec2 drift = up * (0.5f + fxRand() * 0.5f) + Vec2((fxRand() - 0.5f) * 0.5f, (fxRand() - 0.5f) * 0.5f);
                            spawnParticle(hitDrawn, drift, 0.9f + fxRand() * 0.6f, 3.5f + fxRand() * 2.5f, smoke, 3);
                        }
                    }
                    ++app.cutBites;
                }
            }
        }
    }
    if (!digging) app.cutTimer = 0.0f;
    if (oreWhy) sayWhy(oreWhy, 0);
    a.aimWorld = app.laserEnd;
    // Face whatever you're shooting at.
    Vec2 up = (a.pos - p.center).normalize();
    float side = (app.laserEnd.x - a.pos.x) * -up.y + (app.laserEnd.y - a.pos.y) * up.x;
    if (fabsf(side) > 3.0f) a.facing = side > 0.0f ? 1 : -1;
    // Sparks where the beam lands.
    if (app.laserHit) {
        for (int i = 0; i < 2; i++) {
            float ang = fxRand() * 360.0f, sp = 2.0f + fxRand() * 4.0f;
            spawnParticle(app.laserEnd, Vec2(cosd(ang) * sp, sind(ang) * sp),
                          0.18f + fxRand() * 0.25f, 1.4f + fxRand() * 1.2f, sparkCol, 0);
        }
    }
}

static void updateParticles(float dt, float timeScale) {
    Vec2 home = playerPos() - dominantPlanet().center;       // where harvested bits fly to
    home = home + (playerPos() - dominantPlanet().center).normalize() * 4.0f;
    for (size_t i = 0; i < app.particles.size();) {
        App::Particle& q = app.particles[i];
        q.life -= dt;
        bool done = q.life <= 0.0f;
        if (q.mode == 1) {
            // Burst outward for a moment, then home in on the player, faster
            // the longer it has been flying.
            float age = q.maxLife - q.life;
            Vec2 to = home - q.local;
            float d = to.length();
            if (age > 0.16f) {
                float pull = 0.5f + age * 6.0f;
                Vec2 want = d > 0.01f ? to * ((2.0f + age * 16.0f) / d) : Vec2(0, 0);
                float k = pull * 0.12f * timeScale;
                if (k > 1.0f) k = 1.0f;
                q.vel = q.vel + (want - q.vel) * k;
            } else {
                q.vel = q.vel * (1.0f - 0.08f * timeScale);
            }
            if (age > 0.16f && d < 9.0f) done = true;       // collected
        } else if (q.mode == 2 || q.mode == 7) {
            // Ember (or a clod of earth): thrown out, then falls.
            Vec2 down = q.local.normalize() * -1.0f;
            q.vel = q.vel * (1.0f - 0.03f * timeScale) + down * (0.07f * timeScale);
        } else if (q.mode == 3) {
            // Smoke: drifts up, slows, spreads.
            Vec2 upw = q.local.normalize();
            q.vel = q.vel * (1.0f - 0.05f * timeScale) + upw * (0.012f * timeScale);
            q.size += 0.06f * timeScale;
        } else if (q.mode == 4) {
            // Water droplet: thrown up, falls back under the world's own
            // gravity, and is gone when it meets the water again.
            const Planet& wp = dominantPlanet();
            float r = q.local.length();
            Vec2 down = q.local * (-1.0f / (r > 1.0f ? r : 1.0f));
            float g = wp.gravity / (r > 1.0f ? r * r : 1.0f);
            q.vel = q.vel * (1.0f - 0.012f * timeScale) + down * (g * timeScale);
            if (q.maxLife - q.life > 0.12f && wp.sea && r < drawnWaterline(wp) - 1.0f) done = true;
        } else if (q.mode == 5) {
            // Bubble: wobbles upward, gone at the surface.
            const Planet& wp = dominantPlanet();
            float r = q.local.length();
            Vec2 upw = q.local * (1.0f / (r > 1.0f ? r : 1.0f));
            Vec2 side(-upw.y, upw.x);
            float wob = sinf(q.life * 9.0f + q.size * 7.0f) * 0.035f;
            q.vel = q.vel * (1.0f - 0.07f * timeScale) + upw * (0.05f * timeScale) + side * (wob * timeScale);
            if (!wp.sea || r > drawnWaterline(wp) - 1.5f) done = true;
        } else if (q.mode == 6) {
            // Ripple: a ring that spreads and fades where it started.
            q.size += 0.20f * timeScale;
            q.vel = Vec2(0, 0);
        } else {
            q.vel = q.vel * (1.0f - 0.10f * timeScale);
        }
        q.local = q.local + q.vel * timeScale;
        if (done) { q = app.particles.back(); app.particles.pop_back(); }
        else i++;
    }
}

// What the water does around the ship and the astronaut each frame: a
// floating ship rides the swell and sheds rings; exhaust blown at the water
// kicks up spray; someone going into it makes a splash, wading or treading
// water leaves rings, and under it their helmet (and a running jetpack)
// lets bubbles go.
static void updateWaterFx(float dt, float time) {
    Lander& l = app.lander;
    const Planet& p = dominantPlanet();
    l.bob = Vec2(0, 0);
    if (l.ignition > 0.0f) {
        // Burning on the pad: the hull trembles, harder as the burn builds.
        Vec2 up = (l.pos - p.center).normalize();
        float k = std::min(1.0f, l.ignition / 30.0f);
        l.bob = Vec2(-up.y, up.x) * ((fxRand() - 0.5f) * 1.4f * k) + up * ((fxRand() - 0.5f) * 0.6f * k);
    }
    if (!p.sea) { app.wasWet = false; return; }

    Vec2 shipUp = (l.pos - p.center).normalize();
    float shipAng = atan2d(shipUp.y, shipUp.x);
    bool shipOverWater = p.overWater(shipAng);
    if (app.state == LANDED && shipOverWater && app.stuckIdx == app.dominantIdx) {
        // Afloat: a slow rise and fall (drawn only — where the ship IS does
        // not move), and now and then a ring off the hull.
        l.bob += shipUp * (1.0f * sinf(time * 0.52f) + 0.45f * sinf(time * 0.31f + 1.3f));
        app.shipRippleIn -= dt;
        if (app.shipRippleIn <= 0.0f) {
            app.shipRippleIn = 1.5f + fxRand() * 1.4f;
            spawnRipple(p, l.pos + Vec2(-shipUp.y, shipUp.x) * ((fxRand() - 0.5f) * 16.0f), 9.0f + fxRand() * 5.0f);
        }
    }
    if (l.burning() && shipOverWater) {
        // Exhaust on the water: spray fanned up and out from under the
        // nozzle, harder the closer the ship is.
        const float REACH = 150.0f;
        Vec2 jet = l.noseDir() * -1.0f;                 // the way the exhaust goes
        float downward = -jet.dot(shipUp);              // 1 = straight at the water
        float height = dist(l.pos.x, l.pos.y, p.center.x, p.center.y) - p.seaRadius();
        if (downward > 0.3f && height > 0.0f && height < REACH) {
            float near = (1.0f - height / REACH) * l.thrusting;
            Vec2 side(-shipUp.y, shipUp.x);
            Vec2 hit = l.pos + jet * (height / downward);
            Vec2 where = p.center + (hit - p.center).normalize() * (drawnWaterline(p) + 1.0f);
            float col[3];
            sprayColor(p, where, col);
            float n = near * 3.2f * dt * 60.0f;
            int count = (int)n + (fxRand() < n - floorf(n) ? 1 : 0);
            for (int i = 0; i < count; i++) {
                float fan = (fxRand() - 0.5f) * 2.4f, lift = 0.5f + fxRand() * 0.8f;
                float sp = (1.6f + fxRand() * 3.2f) * (0.5f + near);
                spawnParticle(where + side * ((fxRand() - 0.5f) * 22.0f), (shipUp * lift + side * fan) * sp,
                              0.45f + fxRand() * 0.5f, 1.2f + fxRand() * 1.8f, col, 4);
            }
            if (fxRand() < near * 0.10f * dt * 60.0f) spawnRipple(p, hit, 8.0f + fxRand() * 8.0f);
        }
    }

    if (!app.spacewalking) { app.wasWet = false; return; }
    const Astronaut& a = app.astronaut;
    Vec2 up = (a.pos - p.center).normalize();
    Vec2 side(-up.y, up.x);
    bool wetNow = a.wet > 0.0f;
    float falling = -a.vel.dot(up);
    if (wetNow && !app.wasWet && falling > 0.9f && p.overWater(atan2d(up.y, up.x)))
        splashDown(p, a.pos, a.vel, 9.0f);
    app.wasWet = wetNow;
    if (!wetNow) return;
    float speed = a.vel.length();
    // At the surface (in to the shins, head still out) and moving: rings.
    bool atSurface = a.chestDepth < 9.0f && p.overWater(atan2d(up.y, up.x));
    app.rippleIn -= dt * (0.35f + speed);
    if (atSurface && app.rippleIn <= 0.0f) {
        app.rippleIn = 0.55f + fxRand() * 0.3f;
        spawnRipple(p, a.pos + side * ((fxRand() - 0.5f) * 8.0f), 5.0f + fxRand() * 4.0f);
    }
    // Helmet under: bubbles, from where the helmet is drawn.
    app.bubbleIn -= dt;
    if (a.chestDepth > 15.0f && app.bubbleIn <= 0.0f) {
        app.bubbleIn = 0.45f + fxRand() * 0.9f;
        Vec2 helmet = a.pos + up * (Astronaut::HEAD_UP - NearField::WALK_DROP) + side * (5.0f * a.facing);
        int n = 1 + (int)(fxRand() * 2.4f);
        for (int i = 0; i < n; i++)
            spawnBubble(p, helmet + side * ((fxRand() - 0.5f) * 5.0f) + up * (fxRand() * 4.0f), 1.0f + fxRand() * 1.5f);
    }
    // A jetpack run under water churns out a stream of them.
    if (a.jetting && a.chestDepth > 2.0f && fxRand() < 0.55f * dt * 60.0f) {
        Vec2 nozzle = a.pos + up * (2.0f - NearField::WALK_DROP) - side * (6.0f * a.facing);
        spawnBubble(p, nozzle + side * ((fxRand() - 0.5f) * 4.0f), 1.3f + fxRand() * 2.0f);
    }
}

// Beam, impact glow, particles and the "you can shoot this" brackets. World
// space, inside an active batch, drawn over the near field's front items.
// Sealed in, the space shows as a room: a back wall of cement in shadow
// where it stands above the ground (side on, a shut hut is an arch you see
// the trees through, and nothing says it is shut). Fades in as the last gap
// goes, out as one opens.
static void drawSealWall(const Mat3& viewMat, float time) {
    if (app.sealShown <= 0.01f || app.sealWall.empty() || !app.spacewalking) return;
    const Planet& p = dominantPlanet();
    NearField::Frame nf = nearFrame(time);
    Renderer2D& r = app.renderer;
    Vec2 drop = (app.astronaut.pos - p.center).normalize() * NearField::WALK_DROP;
    // (A hair over each other, or the rows show light between them.)
    const float h = SEAL_STEP * 0.5f, lap = 0.2f;
    r.begin(viewMat, app.width, app.height);
    r.fill(0.34f * nf.light[0], 0.34f * nf.light[1], 0.33f * nf.light[2], app.sealShown);
    for (const App::SealRun& run : app.sealWall) {
        Vec2 a = p.center + run.local - drop;
        float x0 = a.x - h - lap, x1 = a.x + (float)(run.n - 1) * SEAL_STEP + h + lap;
        r.quad(x0, a.y - h - lap, x1, a.y - h - lap, x1, a.y + h + lap, x0, a.y + h + lap);
    }
    for (const App::SealQuad& q : app.sealEdge) {
        Vec2 v[4];
        for (int k = 0; k < 4; k++) v[k] = p.center + q.v[k] - drop;
        r.quad(v[0].x, v[0].y, v[1].x, v[1].y, v[2].x, v[2].y, v[3].x, v[3].y);
    }
    r.end();
}

static void drawLaserFx(float time) {
    Renderer2D& r = app.renderer;
    const Planet& p = dominantPlanet();
    float px = 1.0f / app.view.scale;

    // Brackets around the harvestable under the cursor.
    bool overPlant = app.hoverTarget >= 0 && app.hoverTarget < (int)p.harvest.size();
    bool overProp = app.hoverProp >= 0 && app.hoverProp < (int)p.caveProps.size();
    bool overOre = app.hoverOre >= 0 && app.hoverOre < (int)p.ores.size();
    if (app.spacewalking && (overPlant || overProp || overOre)) {
        Vec2 c;
        float rad;
        if (overOre) {
            c = Deposits::center(p, p.ores[app.hoverOre]);
            rad = Deposits::radius(p.ores[app.hoverOre]) + 3.0f * px;
        } else if (overProp) {
            c = CaveField::center(p, p.caveProps[app.hoverProp]);
            rad = CaveField::radius(p.caveProps[app.hoverProp]) + 3.0f * px;
        } else {
            const Planet::Harvestable& h = p.harvest[app.hoverTarget];
            c = NearField::center(p, h);
            rad = NearField::radius(p, h) + 3.0f * px;
        }
        Vec2 up = (c - p.center).normalize(), right(-up.y, up.x);
        float arm = rad * 0.45f, w = 1.5f * px;
        r.fill(1.0f, 1.0f, 1.0f, app.laserOn ? 0.95f : 0.65f);
        for (int sx = -1; sx <= 1; sx += 2) {
            for (int sy = -1; sy <= 1; sy += 2) {
                Vec2 corner = c + right * (rad * sx) + up * (rad * sy);
                Vec2 a1 = corner - right * (arm * sx), a2 = corner - up * (arm * sy);
                r.line(corner.x, corner.y, a1.x, a1.y, w);
                r.line(corner.x, corner.y, a2.x, a2.y, w);
            }
        }
    }

    // The aim stick's mark, until the beam itself says where: a ring on what
    // the tool would reach (the brackets do it for something to mine), and a
    // faint line out to it from the tool.
    if (app.spacewalking && app.aimStick && !app.laserOn && !app.building) {
        Vec2 c = app.aimMark;
        bool sword = app.toolMode == TOOL_SWORD;
        float alpha = app.aimFiring ? 0.9f : 0.6f;
        if (!sword) {
            Vec2 from = app.astronaut.muzzleWorld, d = c - from;
            float len = d.length();
            r.fill(1.0f, 1.0f, 1.0f, 0.22f);
            // Dashes, so it does not read as a beam.
            for (float t = 10.0f * px; t + 4.0f * px < len - 8.0f * px; t += 9.0f * px) {
                Vec2 q0 = from + d * (t / len), q1 = from + d * ((t + 4.0f * px) / len);
                r.line(q0.x, q0.y, q1.x, q1.y, 1.5f * px);
            }
        }
        if (sword || !(overPlant || overProp || overOre)) {
            float rad = (sword ? 3.5f : 6.0f) * px;
            r.fill(1.0f, 1.0f, 1.0f, alpha);
            Vec2 prev = c + Vec2(rad, 0.0f);
            for (int i = 1; i <= 18; i++) {
                Vec2 q = c + Vec2(cosd(i * 20.0f), sind(i * 20.0f)) * rad;
                r.line(prev.x, prev.y, q.x, q.y, 1.5f * px);
                prev = q;
            }
        }
    }

    // Dirt in hand: a ring where the ball would go, cement-grey with a
    // light edge where it can, red where it can't; and a dashed line out to it.
    // Cement in flight: a wet grey glob, drawn stretched along its way.
    for (const App::Glob& g : app.globs) {
        if (g.planet != app.dominantIdx) continue;
        const Planet& gp = app.planets[g.planet];
        Vec2 w = gp.center + g.local;
        Vec2 c = w - (w - gp.center).normalize() * NearField::WALK_DROP;
        Vec2 tail = c - g.dir * std::min(22.0f, 4.0f + g.age * GLOB_SPEED);
        r.fill(0.66f, 0.66f, 0.63f, 0.5f);
        r.line(tail.x, tail.y, c.x, c.y, 5.0f);
        r.fill(0.42f, 0.42f, 0.40f, 1.0f);
        r.circle(c.x, c.y, 4.8f, 14);
        r.fill(0.82f, 0.82f, 0.79f, 1.0f);
        r.circle(c.x, c.y, 4.0f, 14);
        Vec2 hl = c + Vec2(-g.dir.y, g.dir.x) * 1.4f + g.dir * 1.0f;
        r.fill(0.97f, 0.97f, 0.94f, 0.9f);
        r.circle(hl.x, hl.y, 1.4f, 8);
    }
    if (app.spacewalking && app.buildShow) {
        Vec2 c = app.buildAt;
        float rad = BUILD_RADIUS;
        bool held = Input::isMouseDown();
        float ok = app.buildOk ? 1.0f : 0.0f;
        Vec2 from = app.astronaut.muzzleWorld, d = c - from;
        float len = d.length();
        r.fill(1.0f, 1.0f, 1.0f, 0.22f);
        for (float t = 10.0f * px; t + 4.0f * px < len - rad; t += 9.0f * px) {
            Vec2 q0 = from + d * (t / len), q1 = from + d * ((t + 4.0f * px) / len);
            r.line(q0.x, q0.y, q1.x, q1.y, 1.5f * px);
        }
        static const float e[3] = {0.70f, 0.70f, 0.67f};   // (the cement's grey: the body shader's Built run)
        if (app.buildOk) {
            r.fill(e[0], e[1], e[2], held ? 0.55f : 0.35f);
            r.circle(c.x, c.y, rad, 24);
        }
        r.fill(ok > 0.0f ? 1.0f : 1.0f, ok > 0.0f ? 0.95f : 0.42f, ok > 0.0f ? 0.86f : 0.36f, held ? 0.95f : 0.7f);
        Vec2 prev = c + Vec2(rad, 0.0f);
        for (int i = 1; i <= 24; i++) {
            Vec2 q = c + Vec2(cosd(i * 15.0f), sind(i * 15.0f)) * rad;
            r.line(prev.x, prev.y, q.x, q.y, 1.5f * px);
            prev = q;
        }
    }
    // Cement in hand in a space that is shut but for one small gap: the gap,
    // marked (updateSeal), as air puffing out of it. Rings that grow and fade.
    if (app.spacewalking && app.building && app.leak && !app.sealed) {
        Vec2 w = p.center + app.leakAt;
        Vec2 c = w - (w - p.center).normalize() * NearField::WALK_DROP;
        // (Dark under light: it has to show on sky and on cement alike.)
        for (int pass = 0; pass < 2; pass++) {
            for (int k = 0; k < 2; k++) {
                float t = fmodf(time * 0.28f + k * 0.5f, 1.0f);
                float rad = 4.0f + 13.0f * t, a = 1.0f - t;
                if (pass == 0) r.fill(0.04f, 0.12f, 0.24f, 0.55f * a);
                else r.fill(0.42f, 0.93f, 1.0f, a);
                Vec2 prev = c + Vec2(rad, 0.0f);
                for (int i = 1; i <= 24; i++) {
                    Vec2 q = c + Vec2(cosd(i * 15.0f), sind(i * 15.0f)) * rad;
                    r.line(prev.x, prev.y, q.x, q.y, (pass == 0 ? 4.5f : 2.2f) * px);
                    prev = q;
                }
            }
        }
        r.fill(0.04f, 0.12f, 0.24f, 0.8f);
        r.circle(c.x, c.y, 2.6f + 1.2f * px, 12);
        r.fill(0.42f, 0.93f, 1.0f, 1.0f);
        r.circle(c.x, c.y, 2.6f, 12);
    }

    r.setBlend(Renderer2D::Blend::Additive);
    if (app.spacewalking && app.laserOn) {
        // The beam widens toward things in front of the walking line and
        // narrows toward things behind it — it is travelling out of / into the
        // screen, and that taper is what says so.
        Vec2 a = app.astronaut.muzzleWorld, b = app.laserEnd;
        Vec2 d = b - a;
        float len = d.length();
        if (len > 0.5f) {
            Vec2 dir = d * (1.0f / len), n(-dir.y, dir.x);
            float flick = 0.85f + 0.15f * sinf(time * 31.0f);
            float w0 = 2.6f, w1 = 2.6f * NearField::scale(app.laserDepth) * (app.laserDepth < 0 ? 0.75f : 1.25f);
            auto band = [&](float k, float cr, float cg, float cb, float ca) {
                Renderer2D::Color col{cr, cg, cb, ca * flick};
                Vec2 a0 = a + n * (w0 * k), a1 = a - n * (w0 * k);
                Vec2 b0 = b + n * (w1 * k), b1 = b - n * (w1 * k);
                r.triangleV(a0, col, b0, col, b1, col);
                r.triangleV(a0, col, b1, col, a1, col);
            };
            // Collecting: hot orange. Digging: the ship's teal.
            const bool cut = app.laserCutting;
            const float g0[3] = {cut ? 0.20f : 1.0f, cut ? 0.85f : 0.36f, cut ? 0.80f : 0.16f};
            const float g1[3] = {cut ? 0.35f : 1.0f, cut ? 0.95f : 0.55f, cut ? 0.88f : 0.25f};
            const float core[3] = {cut ? 0.85f : 1.0f, cut ? 1.0f : 0.95f, cut ? 0.97f : 0.85f};
            band(3.2f, g0[0], g0[1], g0[2], 0.16f);                 // outer glow
            band(1.6f, g1[0], g1[1], g1[2], 0.38f);
            band(0.55f, core[0], core[1], core[2], 0.95f);          // bright core
            // Muzzle flash + impact.
            r.fill(g1[0], g1[1], g1[2], 0.45f * flick);
            r.circle(a.x, a.y, 4.5f, 14);
            if (app.laserHit) {
                // (Kept small on ore: the piece under the beam is the show.)
                float ir = (cut ? 5.0f : (app.laserOre >= 0 ? 4.0f : 7.0f)) * NearField::scale(app.laserDepth) * flick;
                r.fill(g0[0], g0[1], g0[2], cut ? 0.22f : 0.30f);
                r.circle(b.x, b.y, ir * 1.9f, 18);
                r.fill(core[0], core[1], core[2], 0.75f);
                r.circle(b.x, b.y, ir * 0.7f, 14);
            }
        }
    }
    // Sparks and embers glow (additive)...
    for (const App::Particle& q : app.particles) {
        if (q.mode != 0 && q.mode != 2) continue;
        float t = q.life / q.maxLife;
        Vec2 w = p.center + q.local;
        r.fill(q.r, q.g, q.b, t);
        r.circle(w.x, w.y, q.size * (0.4f + 0.6f * t), 8);
    }
    r.setBlend(Renderer2D::Blend::Normal);
    // ...smoke is soft grey, thinning as it spreads...
    for (const App::Particle& q : app.particles) {
        if (q.mode != 3) continue;
        float t = q.life / q.maxLife;
        Vec2 w = p.center + q.local;
        r.fill(q.r, q.g, q.b, 0.17f * t);
        r.circle(w.x, w.y, q.size, 12);
    }
    // ...water thrown up in drops, bubbles going up through it, and rings
    // spreading on it: flat and pale. A ring is an ellipse lying on the
    // surface — the ground-ellipse rule, flatter, as water is seen at a lower
    // angle across it than the ground at your feet — only the outline.
    for (const App::Particle& q : app.particles) {
        if (q.mode < 4 || q.mode > 6) continue;
        float t = q.life / q.maxLife;
        Vec2 w = p.center + q.local;
        if (q.mode == 4) {
            r.fill(q.r, q.g, q.b, t < 0.5f ? 0.3f + 1.2f * t : 0.9f);
            r.circle(w.x, w.y, q.size * (0.55f + 0.45f * t), 8);
        } else if (q.mode == 5) {
            float grow = 0.7f + 0.3f * (1.0f - t);
            r.fill(q.r, q.g, q.b, 0.30f);
            r.circle(w.x, w.y, q.size * grow, 10);
            r.fill(1.0f, 1.0f, 1.0f, 0.55f);
            r.circle(w.x - q.size * 0.3f * grow, w.y - q.size * 0.3f * grow, q.size * 0.32f * grow, 6);
        } else {
            Vec2 up = q.local.normalize(), right(-up.y, up.x);
            float rx = q.size, ry = q.size * 0.40f;
            const int SEG = 22;
            r.fill(q.r, q.g, q.b, 0.55f * t);
            Vec2 prev = w + right * rx;
            for (int i = 1; i <= SEG; i++) {
                float a = (float)i / SEG * 6.2831853f;
                Vec2 next = w + right * (cosf(a) * rx) + up * (sinf(a) * ry);
                r.line(prev.x, prev.y, next.x, next.y, 1.1f * px + 0.3f);
                prev = next;
            }
        }
    }
    // ...harvested bits are solid chips of what was cut, in its own color, so
    // you can see WHAT you just picked up as it flies to you: a facet lit
    // from above and a shaded one under it, like everything else cut from
    // the ground.
    // ...clods of earth thrown up by a night crawler, solid...
    for (const App::Particle& q : app.particles) {
        if (q.mode != 7) continue;
        float t = q.life / q.maxLife;
        Vec2 w = p.center + q.local;
        r.fill(q.r, q.g, q.b, t < 0.3f ? t / 0.3f : 1.0f);
        r.circle(w.x, w.y, q.size, 8);
    }
    for (const App::Particle& q : app.particles) {
        if (q.mode != 1) continue;
        Vec2 w = p.center + q.local;
        Vec2 up = q.local.normalize(), right(-up.y, up.x);
        float s = q.size * 1.2f;
        Vec2 l = w - right * s, rt = w + right * s, top = w + up * (s * 0.85f), bot = w - up * (s * 0.85f);
        r.fill(q.r * 0.58f, q.g * 0.58f, q.b * 0.58f, 1.0f);
        r.triangle(l.x, l.y, bot.x, bot.y, rt.x, rt.y);
        r.fill(q.r, q.g, q.b, 1.0f);
        r.triangle(l.x, l.y, top.x, top.y, rt.x, rt.y);
    }
}

static void drawCloudsPass(float t) {
    const int N = SHADER_MAX_PLANETS;
    float pos[N * 2] = {0}, outerR[N] = {0}, cover[N] = {0}, storm[N] = {0};
    float lit[N * 3] = {0}, dark[N * 3] = {0};
    int count = (int)app.planets.size();
    if (count > N) count = N;
    for (int i = 0; i < count; i++) {
        const Planet& p = app.planets[i];
        pos[i * 2] = p.center.x; pos[i * 2 + 1] = p.center.y;
        if (p.isSun || !p.atmosphere || p.look.cloudCover <= 0.0f) { outerR[i] = 0.0f; continue; }  // no deck
        float mountainTop = p.maxSurfaceRadius();
        outerR[i] = mountainTop + (p.atmosphereOuterRadius() - mountainTop) * gDebug.cloudHeight;
        cover[i] = p.look.cloudCover;
        // Under rain or snow the deck over you closes over (only while you
        // are down in it: from space a world's clouds stay as they are).
        if (i == app.dominantIdx) storm[i] = 0.45f * app.wxFall * surfaceDressing();
        for (int k = 0; k < 3; k++) {
            lit[i * 3 + k] = p.look.cloudLit[k];
            dark[i * 3 + k] = p.look.cloudDark[k];
        }
    }

    GLuint pr = app.cloudProgram;
    glUseProgram(pr);
    setPassViewUniforms(pr);
    glUniform1f(glGetUniformLocation(pr, "u_time"), t);
    glUniform1i(glGetUniformLocation(pr, "u_planetCount"), count);
    glUniform2fv(glGetUniformLocation(pr, "u_planetPos"), N, pos);
    glUniform1fv(glGetUniformLocation(pr, "u_planetOuterR"), N, outerR);
    glUniform1fv(glGetUniformLocation(pr, "u_cover"), N, cover);
    glUniform1fv(glGetUniformLocation(pr, "u_storm"), N, storm);
    glUniform3fv(glGetUniformLocation(pr, "u_cloudLit"), N, lit);
    glUniform3fv(glGetUniformLocation(pr, "u_cloudDark"), N, dark);
    setLightUniforms(pr);
    glUniform1f(glGetUniformLocation(pr, "u_coverage"), gDebug.cloudCoverage);
    glUniform1f(glGetUniformLocation(pr, "u_falloff"), gDebug.cloudFalloff);
    glUniform1f(glGetUniformLocation(pr, "u_groundClear"), std::max(1.0f, gDebug.cloudGroundClear));
    glUniform1f(glGetUniformLocation(pr, "u_overlay"), spaceOverlay());
    glUniform1f(glGetUniformLocation(pr, "u_nightDarkness"), gDebug.nightDarkness);
    glUniform1f(glGetUniformLocation(pr, "u_softness"), gDebug.nightSoftness);
    Vec2 sunW = sunWorldPos();
    glUniform2f(glGetUniformLocation(pr, "u_sunPos"), sunW.x, sunW.y);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, app.terrainTex);
    glUniform1i(glGetUniformLocation(pr, "u_terrainTex"), 0);

    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);   // premultiplied "over"
    glBindVertexArray(app.fsVao);
    glDrawArrays(GL_TRIANGLES, 0, 6);
}

// Planet body pass (see kBodyFrag): one fullscreen draw filling the rock from
// the density field, with material, slope lighting, the day/night terminator,
// and cave-interior backdrop. Runs before the cows so they stay readable on top.
static bool drawBodyPass(BodyPass pass) {
    // The veil run only has something to draw where holes have been dug; the
    // cave mask, wherever there is a carve window (natural caves live in it).
    if (pass != BodyPass::Main) {
        if (app.activeFieldIdx < 0) return false;
        const Planet& ap = app.planets[app.activeFieldIdx];
        if (!ap.carve.ready()) return false;
        if (pass == BodyPass::Veil && !ap.hasDigs()) return false;
        if (pass == BodyPass::Built && !ap.carve.anyFill()) return false;
    }
    const int N = SHADER_MAX_PLANETS;
    float pos[N * 2] = {0}, maxR[N], baseR[N] = {0}, noiseBand[N] = {0};
    float tones[N * 5 * 3] = {0};
    for (int i = 0; i < N; i++) maxR[i] = -1e9f;   // default: skip
    int count = (int)app.planets.size();
    if (count > N) count = N;
    for (int i = 0; i < count; i++) {
        const Planet& p = app.planets[i];
        pos[i * 2] = p.center.x; pos[i * 2 + 1] = p.center.y;
        if (p.isSun) continue;                      // the star is drawn separately
        maxR[i] = p.maxSurfaceRadius() + 2.0f;
        baseR[i] = p.baseRadius;
        noiseBand[i] = p.noiseIntensity;
        for (int k = 0; k < 5; k++)
            for (int ch = 0; ch < 3; ch++)
                tones[(i * 5 + k) * 3 + ch] = p.look.tones[k][ch];
    }

    GLuint pr = app.bodyProgram;
    glUseProgram(pr);
    setPassViewUniforms(pr);
    glUniform1i(glGetUniformLocation(pr, "u_planetCount"), count);
    glUniform2fv(glGetUniformLocation(pr, "u_planetPos"), N, pos);
    glUniform1fv(glGetUniformLocation(pr, "u_planetMaxR"), N, maxR);
    glUniform1fv(glGetUniformLocation(pr, "u_baseRadius"), N, baseR);
    glUniform1fv(glGetUniformLocation(pr, "u_noiseBand"), N, noiseBand);
    glUniform3fv(glGetUniformLocation(pr, "u_tone"), N * 5, tones);
    {
        float dirt[N * 4] = {0};
        for (int i = 0; i < N && i < (int)app.planets.size(); i++) {
            const PlanetLook& L = app.planets[i].look;
            dirt[i * 4] = L.dirt[0]; dirt[i * 4 + 1] = L.dirt[1]; dirt[i * 4 + 2] = L.dirt[2]; dirt[i * 4 + 3] = L.underDirt;
        }
        glUniform4fv(glGetUniformLocation(pr, "u_dirt"), N, dirt);
        float deep[N * 3] = {0};
        for (int i = 0; i < N && i < (int)app.planets.size(); i++)
            for (int c = 0; c < 3; c++) deep[i * 3 + c] = app.planets[i].look.rockShade[c];
        glUniform3fv(glGetUniformLocation(pr, "u_deepRock"), N, deep);
    }
    setLightUniforms(pr);
    glUniform1i(glGetUniformLocation(pr, "u_activeField"), app.activeFieldIdx);
    glUniform1f(glGetUniformLocation(pr, "u_nightDarkness"), gDebug.nightDarkness);
    glUniform1f(glGetUniformLocation(pr, "u_softness"), gDebug.nightSoftness);
    Vec2 sunW = sunWorldPos();
    glUniform2f(glGetUniformLocation(pr, "u_sunPos"), sunW.x, sunW.y);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, app.terrainTex);
    glUniform1i(glGetUniformLocation(pr, "u_terrainTex"), 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, app.fieldTex);
    glUniform1i(glGetUniformLocation(pr, "u_fieldTex"), 1);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, app.carveTex);
    glUniform1i(glGetUniformLocation(pr, "u_carveTex"), 2);
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, app.fillTex);
    glUniform1i(glGetUniformLocation(pr, "u_fillTex"), 3);
    glUniform1i(glGetUniformLocation(pr, "u_anyFill"),
                app.activeFieldIdx >= 0 && app.planets[app.activeFieldIdx].carve.anyFill() ? 1 : 0);
    glActiveTexture(GL_TEXTURE0);   // leave unit 0 active for the other passes
    {
        // The carve window is stored planet-local; hand the shader its world
        // position this frame (the planet has moved along its orbit).
        const Planet* ap = app.activeFieldIdx >= 0 ? &app.planets[app.activeFieldIdx] : nullptr;
        bool carved = ap && ap->carve.ready();
        glUniform1f(glGetUniformLocation(pr, "u_carveSize"), carved ? (float)CarveMap::N : 0.0f);
        // The front strip runs from the walking line to where the nearest
        // plants stand (NearField owns those numbers).
        glUniform1f(glGetUniformLocation(pr, "u_walkDrop"), NearField::WALK_DROP);
        glUniform1f(glGetUniformLocation(pr, "u_mouthRise"), NearField::MOUTH_RISE);
        glUniform1f(glGetUniformLocation(pr, "u_mouthRound"), NearField::MOUTH_ROUND);
        glUniform1i(glGetUniformLocation(pr, "u_veilPass"),
                    pass == BodyPass::Veil ? 1 : pass == BodyPass::CaveMask ? 2 : pass == BodyPass::Built ? 3 : 0);
        // The front strip starts just under a hole's mouth and runs to where
        // the nearest plants stand.
        glUniform1f(glGetUniformLocation(pr, "u_veilTop"), NearField::WALK_DROP + NearField::MOUTH);
        glUniform1f(glGetUniformLocation(pr, "u_veilBottom"), NearField::groundDrop(NearField::FRONT_DEPTH));
        glUniform1f(glGetUniformLocation(pr, "u_veilAlpha"), gDebug.frontVeil);
        glUniform1f(glGetUniformLocation(pr, "u_holeFloor"), gDebug.holeFloor);
        glUniform1f(glGetUniformLocation(pr, "u_holeDepth"), gDebug.holeDepth);
        Vec2 pp = playerPos();
        glUniform2f(glGetUniformLocation(pr, "u_playerPos"), pp.x, pp.y);
        glUniform1f(glGetUniformLocation(pr, "u_playerIn"), app.inHole);
        // Hot bites, at their world positions this frame.
        float burn[App::MAX_BURNS * 4] = {0};
        int nb = 0;
        if (ap) {
            for (const App::Burn& b : app.burns) {
                if (b.heat <= 0.0f || nb >= App::MAX_BURNS) continue;
                burn[nb * 4 + 0] = ap->center.x + b.local.x;
                burn[nb * 4 + 1] = ap->center.y + b.local.y;
                burn[nb * 4 + 2] = b.heat;
                burn[nb * 4 + 3] = b.radius;
                nb++;
            }
        }
        glUniform4fv(glGetUniformLocation(pr, "u_burn"), App::MAX_BURNS, burn);
        glUniform1i(glGetUniformLocation(pr, "u_burnCount"), nb);

        // Cave lights: the player's lamp first (only down a hole), then the
        // glowing props nearest the camera.
        const int MAX_GLOW = 14;
        float glow[MAX_GLOW * 4] = {0}, glowCol[MAX_GLOW * 3] = {0};
        int ng = 0;
        bool here = ap && app.dominantIdx == app.activeFieldIdx;
        if (here && app.spacewalking && app.inHole > 0.01f) {
            Vec2 lamp = app.astronaut.pos + (app.astronaut.pos - ap->center).normalize() * 18.0f;
            float far = wears(Charm::LANTERN) ? 1.7f : 1.0f;
            glow[0] = lamp.x; glow[1] = lamp.y; glow[2] = 135.0f * far;
            glowCol[0] = 0.20f * app.inHole; glowCol[1] = 0.185f * app.inHole; glowCol[2] = 0.155f * app.inHole;
            ng = 1;
        }
        // The chests that are still shut, in their own light.
        if (here && carved) {
            ChestLight cl[2];
            int n = chestLights(cl, 2);
            for (int k = 0; k < n && ng < MAX_GLOW; k++, ng++) {
                glow[ng * 4 + 0] = cl[k].pos.x; glow[ng * 4 + 1] = cl[k].pos.y;
                glow[ng * 4 + 2] = cl[k].radius * 0.9f;
                glowCol[ng * 3 + 0] = cl[k].col[0] * 0.30f * cl[k].strength;
                glowCol[ng * 3 + 1] = cl[k].col[1] * 0.30f * cl[k].strength;
                glowCol[ng * 3 + 2] = cl[k].col[2] * 0.30f * cl[k].strength;
            }
        }
        if (here && carved) {
            CaveField::Light lights[MAX_GLOW];
            int n = CaveField::lights(*ap, caveFrame(0.0f), lights, MAX_GLOW - ng);
            for (int k = 0; k < n; k++, ng++) {
                glow[ng * 4 + 0] = lights[k].pos.x; glow[ng * 4 + 1] = lights[k].pos.y;
                glow[ng * 4 + 2] = lights[k].radius;
                glowCol[ng * 3 + 0] = lights[k].r; glowCol[ng * 3 + 1] = lights[k].g; glowCol[ng * 3 + 2] = lights[k].b;
            }
        }
        glUniform4fv(glGetUniformLocation(pr, "u_glow"), MAX_GLOW, glow);
        glUniform3fv(glGetUniformLocation(pr, "u_glowCol"), MAX_GLOW, glowCol);
        glUniform1i(glGetUniformLocation(pr, "u_glowCount"), ng);

        // Natural cave mouths near the view.
        const int MAX_MOUTHS = 8;
        float mouths[MAX_MOUTHS * 2] = {0};
        int nm = 0;
        if (ap) {
            float va = atan2d(app.view.focusY - ap->center.y, app.view.focusX - ap->center.x);
            float span = 0.5f * sqrtf((float)app.width * app.width + (float)app.height * app.height) /
                         app.view.scale / (ap->baseRadius > 1.0f ? ap->baseRadius : 1.0f) * RAD2DEG * 1.2f;
            for (const Planet::CaveMouth& cm : ap->caveMouths) {
                float da = fabsf(fmodf(cm.angle - va + 540.0f, 360.0f) - 180.0f);
                if (da > span + cm.half || nm >= MAX_MOUTHS) continue;
                mouths[nm * 2] = fmodf(cm.angle + 360.0f, 360.0f);
                mouths[nm * 2 + 1] = cm.half;
                nm++;
            }
        }
        glUniform2fv(glGetUniformLocation(pr, "u_natMouth"), MAX_MOUTHS, mouths);
        glUniform1i(glGetUniformLocation(pr, "u_natMouthCount"), nm);
        glUniform1f(glGetUniformLocation(pr, "u_carveCell"), CarveMap::CELL);
        glUniform2f(glGetUniformLocation(pr, "u_carveOrigin"),
                    carved ? ap->center.x + ap->carve.originX() : 0.0f,
                    carved ? ap->center.y + ap->carve.originY() : 0.0f);
    }
    if (app.activeFieldIdx >= 0) {
        const TerrainField& f = app.planets[app.activeFieldIdx].field;
        glUniform2f(glGetUniformLocation(pr, "u_fieldOrigin"), f.originX(), f.originY());
        glUniform1f(glGetUniformLocation(pr, "u_fieldCell"), f.cellSize());
        glUniform2f(glGetUniformLocation(pr, "u_fieldSize"), (float)f.cornersX(), (float)f.cornersY());
    } else {
        glUniform1f(glGetUniformLocation(pr, "u_fieldCell"), 250.0f);  // edge-feather scale only
        glUniform2f(glGetUniformLocation(pr, "u_fieldSize"), 1.0f, 1.0f);
    }

    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);   // premultiplied "over"
    glBindVertexArray(app.fsVao);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    return true;
}

// Water pass (see kWaterFrag). mode 0: the water itself, laid down before the
// body pass so the crust is painted over it. mode 1: the water in front of the
// walking line, over the ship and the astronaut, and the water standing in
// flooded holes. mode 2: the water over the lake bed in front of the walking
// line. The last two only for the world you are at, and only up close.
static void drawWaterPass(int mode, float t) {
    const int N = SHADER_MAX_PLANETS;
    int count = (int)app.planets.size();
    if (count > N) count = N;
    bool any = false;
    for (int i = 0; i < count; i++) any = any || app.planets[i].sea;
    if (!any) return;
    const Planet* ap = app.activeFieldIdx >= 0 ? &app.planets[app.activeFieldIdx] : nullptr;
    if (mode != 0 && (!ap || !ap->sea || app.view.scale < 0.08f)) return;

    float pos[N * 2] = {0}, seaR[N] = {0};
    float water[N * 3] = {0}, deep[N * 3] = {0}, top[N * 3] = {0};
    for (int i = 0; i < count; i++) {
        const Planet& p = app.planets[i];
        pos[i * 2] = p.center.x; pos[i * 2 + 1] = p.center.y;
        if (!p.sea) continue;
        seaR[i] = p.seaRadius();
        for (int k = 0; k < 3; k++) {
            water[i * 3 + k] = p.look.water[k];
            deep[i * 3 + k] = p.look.waterDeep[k];
            // The far surface is seen at a glancing angle: it takes on the
            // pale of the sky down at the horizon.
            float v = (p.look.water[k] * 0.56f + p.look.haze[k] * 0.44f) * 1.05f;
            top[i * 3 + k] = v > 1.0f ? 1.0f : v;
        }
    }

    GLuint pr = app.waterProgram;
    glUseProgram(pr);
    setPassViewUniforms(pr);
    glUniform1i(glGetUniformLocation(pr, "u_planetCount"), count);
    glUniform2fv(glGetUniformLocation(pr, "u_planetPos"), N, pos);
    glUniform1fv(glGetUniformLocation(pr, "u_seaR"), N, seaR);
    glUniform3fv(glGetUniformLocation(pr, "u_water"), N, water);
    glUniform3fv(glGetUniformLocation(pr, "u_waterDeep"), N, deep);
    glUniform3fv(glGetUniformLocation(pr, "u_waterTop"), N, top);
    setLightUniforms(pr);
    Vec2 sunW = sunWorldPos();
    glUniform2f(glGetUniformLocation(pr, "u_sunPos"), sunW.x, sunW.y);
    glUniform1f(glGetUniformLocation(pr, "u_time"), t);
    glUniform1i(glGetUniformLocation(pr, "u_mode"), mode);
    glUniform1i(glGetUniformLocation(pr, "u_activeField"), app.activeFieldIdx);
    glUniform1f(glGetUniformLocation(pr, "u_walkDrop"), NearField::WALK_DROP);
    glUniform1f(glGetUniformLocation(pr, "u_stripBottom"), NearField::groundDrop(NearField::FRONT_DEPTH));
    glUniform1f(glGetUniformLocation(pr, "u_tint"), gDebug.waterTint);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, app.terrainTex);
    glUniform1i(glGetUniformLocation(pr, "u_terrainTex"), 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, app.fieldTex);
    glUniform1i(glGetUniformLocation(pr, "u_fieldTex"), 1);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, app.carveTex);
    glUniform1i(glGetUniformLocation(pr, "u_carveTex"), 2);
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, app.wetTex);
    glUniform1i(glGetUniformLocation(pr, "u_wetTex"), 3);
    glActiveTexture(GL_TEXTURE0);
    bool carved = ap && ap->carve.ready();
    glUniform1f(glGetUniformLocation(pr, "u_carveSize"), carved ? (float)CarveMap::N : 0.0f);
    glUniform1f(glGetUniformLocation(pr, "u_carveCell"), CarveMap::CELL);
    glUniform2f(glGetUniformLocation(pr, "u_carveOrigin"),
                carved ? ap->center.x + ap->carve.originX() : 0.0f,
                carved ? ap->center.y + ap->carve.originY() : 0.0f);
    if (ap) {
        const TerrainField& f = ap->field;
        glUniform2f(glGetUniformLocation(pr, "u_fieldOrigin"), f.originX(), f.originY());
        glUniform1f(glGetUniformLocation(pr, "u_fieldCell"), f.cellSize());
        glUniform2f(glGetUniformLocation(pr, "u_fieldSize"), (float)f.cornersX(), (float)f.cornersY());
    } else {
        glUniform1f(glGetUniformLocation(pr, "u_fieldCell"), 250.0f);
        glUniform2f(glGetUniformLocation(pr, "u_fieldSize"), 1.0f, 1.0f);
    }

    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);   // premultiplied "over"
    glBindVertexArray(app.fsVao);
    glDrawArrays(GL_TRIANGLES, 0, 6);
}

// Cave formations grow out of the wall: they are clipped to the cave's open
// space so the rock hides their roots (the flat bases of the spikes). One
// stencil bit, above the ones the ridge layers count in (drawRidges), marks
// that space for the frame; the frame's clear wipes it.
static const GLuint CAVE_STENCIL_BIT = 0x80;
static bool gCaveMasked = false;    // whether this frame's mask was drawn

static void drawCaveMask() {
    glEnable(GL_STENCIL_TEST);
    glStencilMask(CAVE_STENCIL_BIT);
    glStencilFunc(GL_ALWAYS, CAVE_STENCIL_BIT, CAVE_STENCIL_BIT);
    glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    gCaveMasked = drawBodyPass(BodyPass::CaveMask);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glStencilMask(0xFF);
    glDisable(GL_STENCIL_TEST);
    if (gWorldMarkOn) markWorld(true);     // (back to marking the world: see "Dark nights")
}

// Bracket drawing with these to clip it to the cave's open space. Without a
// mask this frame (no carve window) nothing is clipped.
static void beginInCave() {
    if (!gCaveMasked) return;
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_EQUAL, CAVE_STENCIL_BIT, CAVE_STENCIL_BIT);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
}
static void endInCave() {
    glDisable(GL_STENCIL_TEST);
    if (gWorldMarkOn) markWorld(true);     // (back to marking the world: see "Dark nights")
}

// One atmosphere disk (radius = atmosphere top), drawn twice per frame:
// mode 0 = the scattering sky band above the terrain (before the ridges, so
// distant ranges paint over the sky and the terrain paints over them — true
// painter's-order occlusion); mode 1 = the altitude-gated face fill below the
// terrain line (after the body, so the from-space sky sphere tints the rock).
static void drawAtmospherePass(float t, int mode) {
    const int N = SHADER_MAX_PLANETS;
    float pos[N * 2] = {0}, prad[N] = {0}, arad[N] = {0}, gain[N] = {0};
    float betaR[N * 3] = {0}, betaM[N * 3] = {0}, haze[N * 3] = {0};
    int count = (int)app.planets.size();
    if (count > N) count = N;
    for (int i = 0; i < count; i++) {
        const Planet& p = app.planets[i];
        pos[i * 2] = p.center.x; pos[i * 2 + 1] = p.center.y;
        if (p.isSun || !p.atmosphere) continue;     // arad 0 -> shader skips it
        // baseR is the sky-gradient reference; atmoR is the atmosphere top. The
        // actual ground/sky boundary per angle comes from the silhouette rows.
        prad[i] = p.baseRadius;
        arad[i] = p.atmosphereOuterRadius();
        gain[i] = p.look.skyGain;
        for (int k = 0; k < 3; k++) {
            betaR[i * 3 + k] = p.look.skyBeta[k];
            betaM[i * 3 + k] = p.look.mieBeta[k];
            haze[i * 3 + k] = p.look.haze[k];
        }
    }

    GLuint pr = app.atmoProgram;
    glUseProgram(pr);
    setPassViewUniforms(pr);
    glUniform1f(glGetUniformLocation(pr, "u_time"), t);
    glUniform1i(glGetUniformLocation(pr, "u_planetCount"), count);
    glUniform2fv(glGetUniformLocation(pr, "u_planetPos"), N, pos);
    glUniform1fv(glGetUniformLocation(pr, "u_planetRadius"), N, prad);
    glUniform1fv(glGetUniformLocation(pr, "u_atmoRadius"), N, arad);
    glUniform3fv(glGetUniformLocation(pr, "u_betaR"), N, betaR);
    glUniform3fv(glGetUniformLocation(pr, "u_betaM"), N, betaM);
    glUniform1fv(glGetUniformLocation(pr, "u_skyGain"), N, gain);
    glUniform3fv(glGetUniformLocation(pr, "u_hazeCol"), N, haze);
    setLightUniforms(pr);
    glUniform1f(glGetUniformLocation(pr, "u_horizonHaze"), gDebug.horizonHaze);
    glUniform1i(glGetUniformLocation(pr, "u_hazeIdx"), app.dominantIdx);
    glUniform1f(glGetUniformLocation(pr, "u_hazeRef"), app.camGround);
    // About a third of the visible height.
    glUniform1f(glGetUniformLocation(pr, "u_hazeView"),
                0.30f * app.height / (app.view.scale > 1e-6f ? app.view.scale : 1e-6f));
    glUniform1f(glGetUniformLocation(pr, "u_rayleighH"), gDebug.atmRayleighH);
    glUniform1f(glGetUniformLocation(pr, "u_rimH"), gDebug.atmRimH);
    glUniform1f(glGetUniformLocation(pr, "u_mieH"), gDebug.atmMieH);
    glUniform1f(glGetUniformLocation(pr, "u_sunIntensity"), gDebug.atmSunIntensity);
    glUniform1f(glGetUniformLocation(pr, "u_extinction"), gDebug.atmExtinction);
    glUniform1f(glGetUniformLocation(pr, "u_overlay"), spaceOverlay());
    glUniform1i(glGetUniformLocation(pr, "u_mode"), mode);
    Vec2 sunW = sunWorldPos();
    glUniform2f(glGetUniformLocation(pr, "u_sunPos"), sunW.x, sunW.y);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, app.terrainTex);
    glUniform1i(glGetUniformLocation(pr, "u_terrainTex"), 0);

    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);   // premultiplied "over": emits + occludes stars
    glBindVertexArray(app.fsVao);
    glDrawArrays(GL_TRIANGLES, 0, 6);
}

static void syncDebugFromJS();   // defined below

static void init() {
    app.renderer.init();
    initShaderPasses();

    // ---- Generate the solar system ----------------------------------------
    // One seed -> star, planets, moons, orbits, looks, names (system_gen.cpp).
    // The host page picks the seed (?seed= in the URL, else the one remembered
    // in localStorage, else random) and publishes it as window.GAME_SEED.
    unsigned int seed = (unsigned int)EM_ASM_INT({
        var s = (window.GAME_SEED >>> 0) % 2147483647;
        return s > 0 ? s : 1;
    });
    app.system = generateSystem(seed, app.planets);
    app.sunIdx = app.system.sunIdx;
    app.homeIdx = app.system.homeIdx;
    app.dominantIdx = app.stuckIdx = app.homeIdx;
    homePlanet().visited = true;
    printf("=== System %s (seed %u): %d bodies ===\n", app.system.starName.c_str(), seed,
           (int)app.planets.size());
    for (int i = 0; i < (int)app.planets.size(); i++) {
        const Planet& p = app.planets[i];
        printf("  [%d] %-10s %-16s r=%6.0f orbit=%8.0f parent=%d g=%.3f\n", i, p.name.c_str(),
               p.kind.c_str(), p.baseRadius, p.orbitRadius, p.orbitParent,
               p.gravity / (p.baseRadius * p.baseRadius));
    }

    // Home starts with the live destructible field (the player spawns there).
    app.activeFieldIdx = app.homeIdx;
    homePlanet().ensureField();
    uploadFieldTexture();
    for (int i = 0; i < (int)app.planets.size(); i++) uploadTerrainLUT(i);

    // Static clip-space starfield (drawn behind everything).
    unsigned int s = 9871;
    auto rnd = [&s]() { s = s * 1664525u + 1013904223u; return (s >> 8) * (1.0f / 16777216.0f); };
    for (int i = 0; i < 320; i++) {
        app.stars.push_back({rnd() * 2.0f - 1.0f, rnd() * 2.0f - 1.0f,
                             0.0008f + rnd() * 0.0022f, 0.35f + rnd() * 0.65f});
    }
    // Dust motes across three depth planes (far/mid/near by `depth`).
    for (int i = 0; i < 90; i++) {
        float depth = 0.18f + rnd() * 0.82f;          // 0.18 far .. 1.0 near
        app.motes.push_back({rnd() * 2.0f - 1.0f, rnd() * 2.0f - 1.0f,
                             depth, rnd() * 6.2831853f,
                             0.0010f + depth * 0.0040f});
    }

    // Hand the body list to the debug panel (its "Warp to" buttons).
    {
        std::string list;
        for (int i = 0; i < (int)app.planets.size(); i++) {
            const Planet& p = app.planets[i];
            list += std::to_string(i) + "," + p.name + "," + p.kind + "," + (p.isSun ? "1" : "0") + ";";
        }
        EM_ASM({ if (window.setBodies) window.setBodies(UTF8ToString($0)); }, list.c_str());
    }

    Input::init("#canvas");
    // Pull the debug panel's values in BEFORE the first reset, so the run
    // starts with them (a customised Max Fuel used to start at the built-in
    // 250 and only fill up after the first landing).
    syncDebugFromJS();
    // The system's crystals, by role, for the recipes.
    app.sys = Trade::systemOf(app.planets, app.homeIdx);
    // Every bite dug goes to the other players (when there are any).
    Planet::digHook = Net::digHook;
    Planet::fillHook = Net::fillHook;
    // Ready a fresh start behind the title screen, and see whether there is a
    // game to carry on (the page's title buttons call gameStart).
    newGame();
    app.hasSave = readSave();
    // My colour (livery.h): the one this browser keeps (the page picks it at
    // random on a first visit). Online, the server may hand out another, so
    // that nobody in the system shares it (netMyHue).
    setMyHue(EM_ASM_INT({ return window.myHue ? window.myHue() : 171; }));
    app.titleOpen = true;
    EM_ASM({ if (window.showTitle) window.showTitle($0); }, app.hasSave ? 1 : 0);

    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);

    app.startTime = emscripten_get_now() / 1000.0;
    app.lastFrameTime = app.startTime;

    printf("=== Cow Abductor (C++/WebGL) ===\n");
    printf("W/Up - thrust | A/D or Left/Right - rotate | M - system map\n");
}

// ============================================================================
// The approach autopilot.
//
// (The user, 2026-12-07: "We should probably have some auto pilot type thing
// when we're approaching a planet because it's too easy to crash into a moon.
// Maybe it auto sends us into an orbit around the planet or something.")
//
// Coming up on a world out of open space, the ship takes itself into a low
// orbit round it and keeps that orbit until the player steers: any fresh
// touch of the steering takes the ship back, and P turns it off (or asks for
// it). It flies with the ship's own engine and turning (Lander::setThrust,
// targetRotation), so it burns the fuel a player would, and other players
// see it flown.
//
// When (autoWants): closing on a world from above its orbit height, on a path
// that would come down near it, a braking distance out (autoRange: further
// the faster the ship is closing). Not on the way up from a world, and not
// again straight after the player took the ship back: that world is "spent"
// until the ship has been away from it (autoSpent).
//
// How (autoAim): through every place there is one path that just grazes the
// orbit height and gets there at the orbit's speed: a coast in along the
// curve the world's own pull bends it to, with any speed over what the
// engine could still shed in the distance left taken off on the way. The
// autopilot burns toward that path's velocity whenever the ship's is off it.
// Far out that is mostly a small push sideways (to miss the ground by the
// right amount: cheap there, dear close in), near the end it is the braking
// burn. Stopping dead and then building an orbit's speed sideways would cost
// two to four times the fuel. (Tried outside the game first, on the home
// world and its moon: 5 to 12 fuel of the 160 to make orbit round the moon
// from 12 to 30 units a frame, 16 to 23 round the planet, 35 from 100.)
//
// Which way round: the way the ship is already passing the world. But a moon
// is pulled about by its planet (at the home moon's orbit height, by a tenth
// of the moon's own pull), and there an orbit that turns the way the moon
// goes round the planet comes apart inside a minute or two, into the ground
// or away; one that turns the other way holds. So round a world pulled about
// like that (AutoOrbit::tidal) it always takes the way that holds.
//
// And round such a world a circle is not an orbit that stays put. The moons
// here are big for how near their planets are (the highest peaks stand at
// about half the distance at which the planet takes a ship away), and a ship
// left on a circle just over them wanders between 0.8 and 1.4 of its height
// within minutes: into the peaks. Bringing it back to the circle each time
// cost 1 to 4 fuel a minute, for ever. But there is one closed path the
// planet's pull does not disturb: a slight oval, lowest on the line through
// the planet and up to a tenth higher at the sides, flown a few percent
// faster than a circle. A ship put on it stays within a few percent of it
// with the engine off. So that is the orbit it keeps (AutoTrack): worked out
// for the world when the autopilot comes on, by trying speeds across the
// line through the planet until the path closes.
// ============================================================================
static constexpr float AUTO_BRAKE   = 0.6f;    // the share of the engine the braking is planned on (the rest bends the path)
static constexpr float AUTO_LEAD    = 420.0f;  // frames of the closing speed allowed for turning round and bending the path...
static constexpr float AUTO_ROOM    = 0.15f;   // ...and this share of the orbit height on top
static constexpr float AUTO_CLOSING = 0.5f;    // closing slower than this (units a frame) is not coming up on it
static constexpr float AUTO_CATCH   = 1.6f;    // a path that comes within this many orbit heights is an arrival
static constexpr float AUTO_TURN    = 5.0f;    // degrees a frame it turns the ship
static constexpr float AUTO_START   = 0.5f;    // it burns once the ship's velocity is this far off the path's (units a frame)...
static constexpr float AUTO_STOP    = 0.12f;   // ...until it is this close
static constexpr float AUTO_SOFT    = 1.5f;    // nearer than this, the engine is throttled back in proportion
static constexpr float AUTO_REACH   = 4.0f;    // P asks for it within this many orbit heights of a world
static constexpr float AUTO_SPRING  = 0.002f;  // settling onto the kept orbit: this share of the height it is off, a frame
// Keeping an orbit: the ship is settled onto it to within AUTO_TIGHT of the
// orbit's speed, and then left alone until it is AUTO_LOOSE off, in speed or
// (as a share of the height) in height. The two go together: a ship 1% off
// in speed is 4% off in height half a turn later, and comes back by itself.
// (With the settling at 3% and the leaving alone at 15% by one measure of
// both, it was out again every half turn: 0.6 fuel a minute round the moon.)
static constexpr float AUTO_LOOSE   = 0.10f;
static constexpr float AUTO_TIGHT   = 0.006f;

// The orbit it parks in round a world: how far from the center (at its
// lowest, where it is not a circle: see AutoTrack), the height a kept orbit
// is never let under, the speed of a circle there, whether the world's
// parent pulls it about, and the way round that holds then.
//
// As low as is safe, and for a moon that matters: the lower the orbit, the
// less its planet pulls it about (above three quarters of the distance at
// which the planet takes a ship away, nothing holds at all).
struct AutoOrbit { float radius, low, speed; bool tidal; int holds; };
static AutoOrbit autoOrbit(int idx) {
    const Planet& p = app.planets[idx];
    AutoOrbit o;
    // Clear of the highest peak (which stands well over baseRadius +
    // noiseIntensity: the ranges are taller), and well over the top of the
    // air (an orbit in it decays). The peak is looked up once per world.
    static std::vector<float> peaks;
    static unsigned int peaksOf = 0;
    if (peaksOf != app.system.seed || peaks.size() != app.planets.size()) {
        peaksOf = app.system.seed;
        peaks.assign(app.planets.size(), 0.0f);
    }
    if (peaks[idx] <= 0.0f) peaks[idx] = p.maxSurfaceRadius();
    float ground = peaks[idx];
    float top = std::max(ground, p.atmosphereOuterRadius());
    o.radius = std::max(ground * 1.12f + 300.0f, p.atmosphere ? top * 1.10f : 0.0f);
    o.low = top + (o.radius - top) * 0.3f;
    o.speed = sqrtf(std::max(1.0f, p.gravity) / o.radius);
    o.tidal = false;
    o.holds = 1;
    if (p.orbitParent >= 0 && p.orbitParent < (int)app.planets.size() && p.orbitRadius > 1.0f) {
        const Planet& parent = app.planets[p.orbitParent];
        // (Pulled about: the parent's pull across the orbit is over a
        // fiftieth of the world's own there. That is from about a third of
        // the distance at which the parent takes a ship away.)
        float k = o.radius / p.orbitRadius;
        o.tidal = 2.0f * parent.gravity / std::max(1.0f, p.gravity) * k * k * k > 0.02f;
        Vec2 r = p.center - parent.center, v = p.orbitVel - parent.orbitVel;
        o.holds = r.x * v.y - r.y * v.x >= 0.0f ? -1 : 1;
    }
    return o;
}
// The orbit it keeps, as a table round the world: at each of N places (by
// angle from the line parent -> world, turning the way the ship goes), how
// far out the orbit is there and the velocity it has (outward, and round:
// against the world, in a frame that does not turn). `with`: +1 the ship
// goes round the way the world goes round its parent, -1 against it (the
// two are different paths). It is the closed path in the frame that turns
// with the world round its parent (for the star, which goes round nothing,
// a circle). Every world gets it, not only the moons: the star stretches an
// orbit round the home world too, by a hundredth of the planet's pull, and a
// ship left on a plain circle there was a tenth too high within two minutes
// and trimmed back every few turns (5 fuel in 5 minutes). Started square
// across the line through the parent at the orbit height, it comes back
// square across it on the other side at one speed only, found by halving.
// (The parent is put where it is, not taken as far off: a ship coasting from
// the far-off answer strays 8% of its speed from it in fifteen minutes round
// the home moon, from this one under 1%.)
struct AutoTrack {
    static constexpr int N = 48;
    float radius[N], out[N], round[N];
    void at(float turns, float& r, float& vOut, float& vRound) const {
        float u = (turns - floorf(turns)) * N;
        int a = (int)u % N, b = (a + 1) % N;
        float f = u - floorf(u);
        r = radius[a] + (radius[b] - radius[a]) * f;
        vOut = out[a] + (out[b] - out[a]) * f;
        vRound = round[a] + (round[b] - round[a]) * f;
    }
};
static const AutoTrack& autoTrack(int idx, int with) {
    static AutoTrack t;
    static int of = -1, ofWith = 0;
    static unsigned int ofSeed = 0;
    static float ofRadius = 0.0f, ofPull = 0.0f;
    const Planet& p = app.planets[idx];
    AutoOrbit o = autoOrbit(idx);
    if (of == idx && ofWith == with && ofSeed == app.system.seed && ofRadius == o.radius && ofPull == p.gravity) return t;
    of = idx; ofWith = with; ofSeed = app.system.seed; ofRadius = o.radius; ofPull = p.gravity;
    for (int k = 0; k < AutoTrack::N; k++) { t.radius[k] = o.radius; t.out[k] = 0.0f; t.round[k] = o.speed; }
    if (p.orbitParent < 0 || p.orbitParent >= (int)app.planets.size() || p.orbitRadius <= 1.0f) return t;
    const double way = with >= 0 ? 1.0 : -1.0;

    const double mu = p.gravity, x0 = o.radius;
    const double far = p.orbitRadius, big = app.planets[p.orbitParent].gravity;
    const double om = sqrt(big / (far * far * far));        // the world's turn round its parent, a frame
    // (x: out along the line from the parent, from the world's center; y:
    // the way the world goes; the ship sets off along y times `way`. The
    // frame turns about the parent, which is at (-far, 0).)
    auto rate = [&](const double s[4], double d[4]) {
        double r3 = pow(s[0] * s[0] + s[1] * s[1], 1.5);
        double X = far + s[0];
        double R3 = pow(X * X + s[1] * s[1], 1.5);
        d[0] = s[2]; d[1] = s[3];
        d[2] = 2.0 * om * s[3] + om * om * X - big * X / R3 - mu * s[0] / r3;
        d[3] = -2.0 * om * s[2] + om * om * s[1] - big * s[1] / R3 - mu * s[1] / r3;
    };
    auto step = [&](double s[4], double dt) {
        double k1[4], k2[4], k3[4], k4[4], q[4];
        rate(s, k1);
        for (int i = 0; i < 4; i++) q[i] = s[i] + 0.5 * dt * k1[i];
        rate(q, k2);
        for (int i = 0; i < 4; i++) q[i] = s[i] + 0.5 * dt * k2[i];
        rate(q, k3);
        for (int i = 0; i < 4; i++) q[i] = s[i] + dt * k3[i];
        rate(q, k4);
        for (int i = 0; i < 4; i++) s[i] += dt / 6.0 * (k1[i] + 2.0 * k2[i] + 2.0 * k3[i] + k4[i]);
    };
    // Half way round from (x0, 0) at speed v: how fast it is still moving
    // along the line when it crosses it again (0 = square across: closed).
    auto half = [&](double v, double& across) {
        double s[4] = {x0, 0.0, 0.0, way * v};
        for (int i = 0; i < 6000; i++) {
            double b[4] = {s[0], s[1], s[2], s[3]};
            step(s, 4.0);
            if (i > 3 && b[1] * way > 0.0 && s[1] * way <= 0.0) {
                double f = -b[1] / (s[1] - b[1]);
                across = b[2] + f * (s[2] - b[2]);
                return true;
            }
            if (s[0] * s[0] + s[1] * s[1] > 16.0 * x0 * x0) return false;     // gone
        }
        return false;
    };
    double circle = sqrt(mu / x0) - way * om * x0;
    // (Looked for within an eighth of a circle's speed either way: further
    // out the trial paths leave before they come round. Found at 1.2% over
    // it round the home world going with its turn, 3.6% round its moon.)
    double lo = circle * 0.88, hi = circle * 1.12, flo = 0.0, fhi = 0.0;
    if (!half(lo, flo) || !half(hi, fhi) || (flo > 0.0) == (fhi > 0.0)) return t;     // nothing holds here: the circle will have to do
    for (int i = 0; i < 40; i++) {
        double mid = 0.5 * (lo + hi), fm = 0.0;
        if (!half(mid, fm)) return t;
        if ((fm > 0.0) == (flo > 0.0)) { lo = mid; flo = fm; } else hi = mid;
    }
    // Once round it, noting it down place by place.
    AutoTrack made;
    bool have[AutoTrack::N] = {false};
    int got = 0;
    double s[4] = {x0, 0.0, 0.0, way * 0.5 * (lo + hi)};
    for (int i = 0; i < 20000 && got < AutoTrack::N; i++) {
        double r = sqrt(s[0] * s[0] + s[1] * s[1]);
        double turns = way * atan2(s[1], s[0]) / (2.0 * M_PI);
        turns -= floor(turns);
        int k = std::min(AutoTrack::N - 1, (int)(turns * AutoTrack::N));
        if (!have[k]) {
            // (Its velocity against the world, without the frame's turning.)
            double vx = s[2] - om * s[1], vy = s[3] + om * s[0];
            have[k] = true;
            got++;
            made.radius[k] = (float)r;
            made.out[k] = (float)((vx * s[0] + vy * s[1]) / r);
            made.round[k] = (float)(way * (vy * s[0] - vx * s[1]) / r);
        }
        if (r > 4.0 * x0) return t;
        step(s, 2.0);
    }
    if (got == AutoTrack::N) t = made;
    return t;
}
// How far from a world's center it comes on, for a ship there closing at this
// rate: the orbit height, the distance the engine needs to shed the speed it
// would arrive with over the orbit's, and room to turn.
static float autoShed(const Planet& p, const AutoOrbit& o, float r, float speed2) {
    float arrive2 = speed2 + 2.0f * p.gravity * (1.0f / o.radius - 1.0f / std::max(r, o.radius));
    return std::max(0.0f, arrive2 - o.speed * o.speed) / (2.0f * gDebug.thrust * AUTO_BRAKE);
}
static float autoRange(const Planet& p, const AutoOrbit& o, float r, float closing, float speed2) {
    return o.radius * (1.0f + AUTO_ROOM) + autoShed(p, o, r, speed2) + std::max(0.0f, closing) * AUTO_LEAD;
}
// The lowest and highest the ship's coast round a world would take it, by
// that world's pull alone (center distances; `high` is huge on a path that
// does not come back).
static void autoApses(const Planet& p, Vec2 rel, Vec2 vel, float& low, float& high) {
    double r = std::max(1.0f, rel.length()), gm = std::max(1.0f, p.gravity);
    double energy = 0.5 * vel.lengthSq() - gm / r;
    double h = (double)rel.x * vel.y - (double)rel.y * vel.x;
    double ecc = sqrt(std::max(0.0, 1.0 + 2.0 * energy * h * h / (gm * gm)));
    low = (float)(h * h / (gm * (1.0 + ecc)));
    high = ecc < 0.999 ? (float)(h * h / (gm * (1.0 - ecc))) : 1e30f;
}
// What is to be burned: the velocity the grazing path has where the ship is
// (see above), less the ship's own. `rel`, `vel`: the ship against the world.
static Vec2 autoAim(const Planet& p, const AutoOrbit& o, int sense, Vec2 rel, Vec2 vel) {
    float r = std::max(1.0f, rel.length());
    Vec2 out = rel * (1.0f / r);
    Vec2 along = Vec2(-out.y, out.x) * (float)sense;
    float gm = std::max(1.0f, p.gravity), brake = gDebug.thrust * AUTO_BRAKE;
    float down, round;      // the path's speed toward the world (negative) and round it
    if (r >= o.radius) {
        // Speeds are measured as what they would be on arrival at the orbit
        // height (coasting keeps that, and a burn against the way it is
        // going takes it off at the engine's rate over the ground covered).
        float well = 2.0f * gm * (1.0f / o.radius - 1.0f / r);
        float circle2 = gm / o.radius;
        float least = circle2 * 2.0f * r / (r + o.radius);                      // the least that comes up this high at all
        float most = std::max(least, circle2 + 2.0f * brake * (r - o.radius));  // the most that can still be shed
        float arrive2 = std::clamp(vel.lengthSq() + well, least, most);
        round = o.radius * sqrtf(arrive2) / r;
        down = -sqrtf(std::max(0.0f, arrive2 - well - round * round));
    } else {
        // Under it: back up, at a circle's speed.
        round = sqrtf(gm / r);
        down = 2.0f * (o.radius - r) * sqrtf(brake / o.radius);
    }
    return out * down + along * round - vel;
}

// Is the player's hand on the ship's steering?
static bool steering() {
    return Input::isKeyDown(Input::KEY_W) || Input::isKeyDown(Input::KEY_UP) ||
           Input::isKeyDown(Input::KEY_A) || Input::isKeyDown(Input::KEY_LEFT) ||
           Input::isKeyDown(Input::KEY_D) || Input::isKeyDown(Input::KEY_RIGHT) || Input::stickX() != 0.0f;
}
// The HUD's line: what it is doing ("" = off).
static void autoShow() {
    std::string text;
    if (app.autoBody >= 0)
        text = app.autoHold ? "Holding orbit" : "Making orbit";      // (which world: the notice said, and it is the one ahead)
    EM_ASM({ if (window.setAutopilot) window.setAutopilot(UTF8ToString($0)); }, text.c_str());
}
static void autoOn(int idx) {
    const Planet& p = app.planets[idx];
    AutoOrbit o = autoOrbit(idx);
    Vec2 rel = app.lander.pos - p.center, vel = app.lander.vel - p.orbitVel;
    app.autoBody = idx;
    app.autoSense = o.tidal ? o.holds : (rel.x * vel.y - rel.y * vel.x >= 0.0f ? 1 : -1);
    app.autoHold = app.autoRest = app.autoBurn = false;
    app.autoKeys = steering();
    app.warp = 1;
    notice("Autopilot on: making orbit round " + displayName(p) + ". Steer to take the ship back");
    autoShow();
}
// Through a jump: the ship comes out in the orbit the autopilot keeps round
// the new system's home world (the user, 2026-12-08: "Maybe it should take
// us into orbit of a planet instead"), over the place a drop-in would have
// come down by (startRun has picked it), the autopilot holding it. From there
// you go down yourself, or anywhere else.
static void arriveInOrbit() {
    const int idx = app.homeIdx;
    const Planet& p = app.planets[idx];
    AutoOrbit o = autoOrbit(idx);
    Lander& l = app.lander;
    Vec2 out = (l.pos - p.center).normalize();     // (startRun's drop spot)
    int sense = o.tidal ? o.holds : 1;
    float turns = 0.0f;
    if (p.orbitParent >= 0 && p.orbitParent < (int)app.planets.size()) {
        Vec2 line = p.center - app.planets[p.orbitParent].center;
        turns = (atan2f(out.y, out.x) - atan2f(line.y, line.x)) / (2.0f * (float)M_PI) * (float)sense;
    }
    float trackR, trackOut, trackRound;
    autoTrack(idx, sense == o.holds ? -1 : 1).at(turns, trackR, trackOut, trackRound);
    Vec2 along = Vec2(-out.y, out.x) * (float)sense;
    l.pos = p.center + out * trackR;
    l.vel = p.orbitVel + out * trackOut + along * trackRound;
    l.rotation = l.targetRotation = atan2d(along.y, along.x) + 90.0f;   // nose along the way it goes
    app.state = PLAYING;
    app.autoBody = idx;
    app.autoSense = sense;
    app.autoHold = true;
    app.autoRest = app.autoBurn = false;
    app.autoKeys = false;
    autoShow();
    notice("In orbit round " + displayName(p) + ": the autopilot is holding it. Steer to take the ship back");
    float alt = std::max(1.0f, trackR - p.surfaceRadius(atan2d(out.y, out.x)));
    app.camAlt = alt;
    app.view.focusX = l.pos.x;
    app.view.focusY = l.pos.y;
    app.view.scale = std::fmin(gDebug.cameraGroundZoom, app.height * gDebug.cameraFraming / alt);
}

// Off: `why` is said, if anything; that world is done with until the ship
// has been away from it.
static void autoOff(const char* why) {
    if (app.autoBody < 0) return;
    app.autoSpent = app.autoBody;
    app.autoBody = -1;
    app.autoHold = app.autoRest = app.autoBurn = false;
    if (why) notice(why);
    autoShow();
}
// Off, and nothing remembered (a new game, another system).
static void autoReset() {
    bool was = app.autoBody >= 0;
    app.autoBody = app.autoSpent = -1;
    app.autoHold = app.autoRest = app.autoBurn = false;
    if (was) autoShow();
}
// Is the ship coming up on this world, near enough to start?
static bool autoWants(int idx) {
    const Planet& p = app.planets[idx];
    if (p.isSun || idx == app.autoSpent) return false;
    AutoOrbit o = autoOrbit(idx);
    Vec2 rel = app.lander.pos - p.center, vel = app.lander.vel - p.orbitVel;
    float r = rel.length();
    if (r < o.radius * 1.02f) return false;
    float closing = -vel.dot(rel) / r;
    if (closing < AUTO_CLOSING || r > autoRange(p, o, r, closing, vel.lengthSq())) return false;
    float low, high;
    autoApses(p, rel, vel, low, high);
    return low < o.radius * AUTO_CATCH;
}
// Seconds (frames) until the ship comes down to a world's orbit height, at
// the rate it is closing on it now.
static float autoArrival(int idx) {
    const Lander& l = app.lander;
    const Planet& w = app.planets[idx];
    Vec2 rel = l.pos - w.center;
    float r = rel.length(), closing = -(l.vel - w.orbitVel).dot(rel) / std::max(1.0f, r);
    return (r - autoOrbit(idx).radius) / std::max(0.01f, closing);
}
// Of the worlds it could come on for, the one the ship comes to first (a
// moon with its planet behind it is the moon); -1 = none. With `than` (a
// world it is already on for): only one reached sooner than that.
static int autoSoonest(int than) {
    int best = -1;
    float soonest = than >= 0 ? autoArrival(than) : 1e30f;
    for (int i = 0; i < (int)app.planets.size(); i++) {
        if (i == than || !autoWants(i)) continue;
        float in = autoArrival(i);
        if (in < soonest) { soonest = in; best = i; }
    }
    return best;
}
// P: off if it is on, else on for the world the ship is at.
static void autoKey() {
    if (app.autoBody >= 0) {
        autoOff("Autopilot off: the ship is yours");
        return;
    }
    if (app.lander.fuel <= 0.0f) {
        notice("Autopilot: the tank is empty");
        return;
    }
    // The world it is nearest, in orbit heights.
    int best = -1;
    float bestK = AUTO_REACH;
    for (int i = 0; i < (int)app.planets.size(); i++) {
        if (app.planets[i].isSun) continue;
        float k = (app.lander.pos - app.planets[i].center).length() / autoOrbit(i).radius;
        if (k < bestK) { bestK = k; best = i; }
    }
    if (best < 0) {
        notice("Autopilot: no world near enough to orbit. It comes on by itself as you come up on one");
        return;
    }
    const Planet& p = app.planets[best];
    float top = std::max(p.baseRadius + p.noiseIntensity, p.atmosphereOuterRadius());
    if ((app.lander.pos - p.center).length() < top * 1.01f) {
        notice(p.atmosphere ? "Autopilot: too low. It makes orbit from above the air"
                            : "Autopilot: too low. Climb clear of the ground first");
        return;
    }
    autoOn(best);
}
// How far over a world's clear height a warp at it stops, for braking's sake
// (warpAllowed): the same distance the autopilot starts from.
static float autoWarpStop(int idx, float r, float closing, float speed2) {
    const Planet& p = app.planets[idx];
    return autoShed(p, autoOrbit(idx), r, speed2) + closing * AUTO_LEAD;
}
// One frame of it, in flight: comes on if the ship is coming up on a world,
// and flies the ship while it is on. True = it has the steering this frame
// (the player's is not read).
static bool autopilot(float timeScale) {
    Lander& l = app.lander;
    const int n = (int)app.planets.size();
    if (!l.active || app.spacewalking || app.jumpTime >= 0.0f) {
        autoReset();
        return false;
    }
    // A world the ship is down inside (the start, a lift-off) is no arrival...
    if (app.autoBody != app.dominantIdx &&
        (l.pos - dominantPlanet().center).length() < autoOrbit(app.dominantIdx).radius * 0.9f)
        app.autoSpent = app.dominantIdx;
    // ...and a world is forgotten once the ship is well away and going away.
    if (app.autoSpent >= n) app.autoSpent = -1;
    if (app.autoSpent >= 0) {
        const Planet& s = app.planets[app.autoSpent];
        Vec2 rel = l.pos - s.center;
        if (rel.length() > autoOrbit(app.autoSpent).radius * 2.5f && (l.vel - s.orbitVel).dot(rel) >= 0.0f)
            app.autoSpent = -1;
    }
    if (app.autoBody >= n) autoReset();
    if (app.autoBody < 0) {
        if (l.fuel <= 0.0f) return false;       // (nothing to fly it with)
        int best = autoSoonest(-1);
        if (best < 0) return false;
        autoOn(best);
    } else if (!app.autoHold) {
        // Still on the way in: a world the ship now comes to sooner takes
        // over. (A planet's braking distance is the longer, so coming at a
        // moon it came on for the planet first, and took the ship into
        // orbit round that instead.)
        // (Not once nearly there: then it is that world's.)
        const Planet& on = app.planets[app.autoBody];
        if ((l.pos - on.center).length() > autoOrbit(app.autoBody).radius * 1.3f) {
            int sooner = autoSoonest(app.autoBody);
            if (sooner >= 0) autoOn(sooner);
        }
    }

    // The player's hand on the steering takes the ship back (a key that was
    // already down when it came on, once it has been let go and pressed again).
    if (!steering()) app.autoKeys = false;
    else if (!app.autoKeys) {
        autoOff("Autopilot off: the ship is yours");
        return false;
    }
    if (l.fuel <= 0.0f) {
        autoOff("Autopilot off: the tank is empty");
        return false;
    }

    const Planet& p = app.planets[app.autoBody];
    AutoOrbit o = autoOrbit(app.autoBody);
    Vec2 rel = l.pos - p.center, vel = l.vel - p.orbitVel;
    float r = std::max(1.0f, rel.length());
    float climb = vel.dot(rel) / r;
    Vec2 burn;
    float off;
    // Keeping an orbit it has made (unless the ship has been thrown right
    // out of it: then it is made again).
    if (app.autoHold && r < o.radius * 1.7f) {
        // Where the kept orbit is, at this place round the world, and how
        // it moves there (AutoTrack); the ship is eased onto it.
        float turns = 0.0f;
        if (p.orbitParent >= 0 && p.orbitParent < n) {
            Vec2 line = p.center - app.planets[p.orbitParent].center;
            turns = (atan2f(rel.y, rel.x) - atan2f(line.y, line.x)) / (2.0f * (float)M_PI) * (float)app.autoSense;
        }
        float trackR, trackOut, trackRound;
        // (o.holds is the way round AGAINST the world's own.)
        autoTrack(app.autoBody, app.autoSense == o.holds ? -1 : 1).at(turns, trackR, trackOut, trackRound);
        Vec2 out = rel * (1.0f / r);
        Vec2 along = Vec2(-out.y, out.x) * (float)app.autoSense;
        float ease = std::clamp((trackR - r) * AUTO_SPRING, -0.2f * o.speed, 0.2f * o.speed);
        burn = out * (trackOut + ease) + along * trackRound - vel;
        off = burn.length();
        app.autoTrace[0] = turns - floorf(turns); app.autoTrace[1] = trackR; app.autoTrace[2] = trackOut;
        app.autoTrace[3] = trackRound; app.autoTrace[4] = off;
        // It rests while the ship stays near that orbit (a little wander is
        // its own, and costs nothing), and settles it again when it has
        // gone far off it, or low.
        float offSpeed = (out * trackOut + along * trackRound - vel).length();
        if (app.autoRest) {
            if (offSpeed > AUTO_LOOSE * o.speed || fabsf(trackR - r) > AUTO_LOOSE * o.radius ||
                (r < o.low && climb < 0.0f)) app.autoRest = app.autoBurn = false;
        } else if (offSpeed < AUTO_TIGHT * o.speed && fabsf(trackR - r) < 0.003f * o.radius) {
            // (On it, not merely heading for it: a ship still easing in from
            // 1% off in height is doing 2% of the orbit's speed toward it,
            // and left at that it swings 6% low half a turn on.)
            app.autoRest = true;
        }
        if (app.autoRest) app.autoBurn = false;
        else if (!app.autoBurn && off > AUTO_TIGHT * 1.5f * o.speed) app.autoBurn = true;
        else if (app.autoBurn && off < AUTO_TIGHT * 0.5f * o.speed) app.autoBurn = false;
    } else {
        burn = autoAim(p, o, app.autoSense, rel, vel);
        off = burn.length();
        float low, high;
        autoApses(p, rel, vel, low, high);
        // Made it: a near circle at the height. (The orbit to keep is not
        // quite that circle: it is settled onto next.) Or near enough that
        // the path in wants no more burning: the keeping settles it. (A ship
        // left 5% high at the far side, with nothing more to burn here, went
        // round like that for two minutes, seed 3's sixth world.)
        if (low > o.radius * 0.97f &&
            (high < o.radius * 1.04f || (high < o.radius * 1.08f && !app.autoBurn && off < AUTO_START))) {
            app.autoRest = false;
            app.autoBurn = false;
            if (!app.autoHold) {
                app.autoHold = true;
                notice("In orbit round " + displayName(p) + ": the autopilot is holding it. Steer to take the ship back");
                autoShow();
            }
        } else {
            app.autoRest = false;
            if (!app.autoBurn && off > AUTO_START) app.autoBurn = true;
            else if (app.autoBurn && off < AUTO_STOP) app.autoBurn = false;
        }
    }

    // The nose to the burn: or, resting in orbit, the way the ship is going.
    Vec2 to = l.noseDir();
    // (While it wants the engine the nose follows the burn however small it
    // is. With that left at 0.2, a moon's orbit, flown at 9 units a frame and
    // trimmed to a twentieth of one, was wanted trimmed for minutes on end
    // and never was: the nose was not turned to do it.)
    if (app.autoRest) { if (vel.length() > 0.1f) to = vel.normalize(); }
    else if (off > (app.autoBurn ? 1e-3f : 0.2f)) to = burn * (1.0f / off);
    float turn = atan2d(to.x, -to.y) - l.targetRotation;
    turn -= 360.0f * floorf((turn + 180.0f) / 360.0f);        // the short way round
    float step = AUTO_TURN * timeScale;
    l.targetRotation += std::clamp(turn, -step, step);
    float power = 0.0f;
    if (app.autoBurn && off > 1e-4f && l.noseDir().dot(burn) / off > 0.96f)
        power = std::clamp(off / AUTO_SOFT, 0.05f, 1.0f);
    l.setThrust(power);
    return true;
}

static void pollInput(float timeScale) {
    Lander& l = app.lander;

    // (The autopilot's turn first: with it flying, the steering is not read,
    // only watched for a take-over.)
    if (autopilot(timeScale)) {
        l.abducting = Input::isKeyDown(Input::KEY_SPACE);
        return;
    }

    bool left  = Input::isKeyDown(Input::KEY_A) || Input::isKeyDown(Input::KEY_LEFT);
    bool right = Input::isKeyDown(Input::KEY_D) || Input::isKeyDown(Input::KEY_RIGHT);
    // A key turns the ship at one rate; the touch pad's stick turns it as far
    // as it is pushed, so a small push is a slow turn (lining up a landing).
    float turn = (right ? 1.0f : 0.0f) - (left ? 1.0f : 0.0f);
    if (Input::stickX() != 0.0f) turn = Input::stickX();
    if (turn != 0.0f) l.rotate(0.2f * turn * timeScale);

    bool thrust = Input::isKeyDown(Input::KEY_W) || Input::isKeyDown(Input::KEY_UP);
    l.setThrust(thrust && l.fuel > 0 ? 1.0f : 0.0f);

    // Tractor beam fires straight down the ship's local axis while space is held.
    l.abducting = Input::isKeyDown(Input::KEY_SPACE);
}

// Frames the stick is held up, off the ground, before the jetpack lights (dry / in the water).
static constexpr float STICK_JET_AFTER = 10.0f;
static constexpr float STICK_JET_WET = 36.0f;

// Is there ladder here to climb: up (dir > 0), down (dir < 0), or to hold on
// to (0)? A ladder runs up the back wall of a module that has another
// standing on it, under the trapdoor, and on through it to the floor above.
// `me`: the figure's feet, planet-local.
static bool ladderFor(const Planet& p, Vec2 me, int dir) {
    const float hh = Planet::Room::H * 0.5f, T = Planet::Room::WALL;
    for (const Planet::Room& r : p.rooms) {
        if (!r.hatchUp || !r.holds(me, Planet::Room::H)) continue;
        Vec2 f = r.frame(me);
        if (f.x < Planet::Room::HATCH_X0 + 3.0f || f.x > Planet::Room::HATCH_X1 - 3.0f) continue;
        float bottom = -hh + T, top = hh + T + 6.0f;           // its floor .. just over the floor above
        if (f.y < bottom - 2.0f || f.y > top) continue;
        if (dir > 0 && f.y < top - 1.0f) return true;
        if (dir < 0 && f.y > bottom + 4.0f) return true;
        // (Holding on: only part-way. At its foot you stand on the floor;
        // over the floor above, on the trapdoor.)
        if (dir == 0 && f.y > bottom + 5.0f && f.y < hh + 1.0f) return true;
    }
    return false;
}

static void pollInputAstronaut(float timeScale) {
    Astronaut& a = app.astronaut;
    Planet& p = dominantPlanet();

    bool left  = Input::isKeyDown(Input::KEY_A) || Input::isKeyDown(Input::KEY_LEFT);
    bool right = Input::isKeyDown(Input::KEY_D) || Input::isKeyDown(Input::KEY_RIGHT);
    // On the ground these run; in the air they steer (see Astronaut::move).
    if (left)  a.walkLeft(p, timeScale);
    if (right) a.walkRight(p, timeScale);
    // (The task line's first steps: a second's walk, a jump, a moment on
    // the jetpack. moveStep in objective.)
    if ((left != right) && a.grounded && !(app.flags & App::F_WALKED)) {
        app.walkedT += timeScale / 60.0f;
        if (app.walkedT > 1.0f) app.flags |= App::F_WALKED;
    }

    bool jumpKey = Input::isKeyDown(Input::KEY_W) || Input::isKeyDown(Input::KEY_UP);
    bool downKey = Input::isKeyDown(Input::KEY_S) || Input::isKeyDown(Input::KEY_DOWN);
    // On the ladder between two modules, up and down climb it (climbLadder),
    // and letting go part-way holds on. Stepping off sideways, or the
    // jetpack, lets go.
    {
        Vec2 me = a.pos - p.center;
        bool was = app.climb != 0 || app.hanging;
        app.climb = jumpKey && ladderFor(p, me, +1) ? 1 : downKey && ladderFor(p, me, -1) ? -1 : 0;
        app.hanging = app.climb == 0 && was && !a.grounded && !left && !right &&
                      !Input::isKeyDown(Input::KEY_SPACE) && ladderFor(p, me, 0);
        if (app.climb != 0) app.noJump = true;
        if (!jumpKey) app.noJump = false;
    }
    bool climbing = app.climb != 0 || app.hanging;
    // Charm::UPDRAFT: up pressed again in mid-air is a second jump (one,
    // until you next stand on something, climb or swim).
    bool jumpPressed = jumpKey && !app.prevUpKey;
    app.prevUpKey = jumpKey;
    if (a.grounded || climbing || a.wet > 0.0f) app.airJumps = 0;
    if (jumpKey && a.grounded && !climbing && !app.noJump) { a.jump(p); app.flags |= App::F_HOPPED; }
    else if (jumpPressed && !a.grounded && !climbing && a.wet <= 0.0f && app.airJumps < 1 && wears(Charm::UPDRAFT)) {
        app.airJumps++;
        Vec2 up = (a.pos - p.center).normalize(), side(-up.y, up.x);
        a.vel = a.vel + up * (gDebug.jumpSpeed - a.vel.dot(up));
        a.jumpGrace = 8.0f;
        // A puff of the air you kicked off, out to both sides under the boots.
        const Charm::Def& d = Charm::def(Charm::UPDRAFT);
        const float col[3] = {d.r, d.g, d.b};
        Vec2 feet = a.pos - up * NearField::WALK_DROP;
        for (int i = 0; i < 10; i++) {
            float s = i % 2 ? 1.0f : -1.0f;
            spawnParticle(feet + side * (s * 3.0f), side * (s * (0.8f + 1.6f * fxRand())) - up * (0.2f + 0.5f * fxRand()),
                          0.28f + 0.2f * fxRand(), 1.5f, col, 0);
        }
    }
    // In water the same key swims up (and holds you at the surface); S dives.
    else if (jumpKey && !climbing) a.swim(p, timeScale, +1);
    if (downKey && !climbing) a.swim(p, timeScale, -1);
    // Shift slides (and so does down, on dry ground: the touch pad's stick
    // pulled down). Read by Astronaut::update.
    a.slideHeld = (Input::isKeyDown(Input::KEY_SHIFT) || downKey) && !climbing;

    a.jetting = false;
    // On the touch pad's stick up is the jump, and held on once you are off
    // the ground it is the jetpack as well — after a beat, so a flick is only
    // a jump. (Swimming, that waits for your head to be out, and longer: up
    // there treads water first.)
    bool stickUp = jumpKey && Input::stickY() > 0.3f && !a.grounded && (a.wet <= 0.0f || a.chestDepth < 4.0f);
    app.stickAir = stickUp ? app.stickAir + timeScale : 0.0f;
    bool stickJet = app.stickAir > (a.wet > 0.0f ? STICK_JET_WET : STICK_JET_AFTER);
    if (Input::isKeyDown(Input::KEY_SPACE) || stickJet) a.jetpack(p, timeScale);
    if (a.jetting && !(app.flags & App::F_JETTED)) {
        app.jettedT += timeScale / 60.0f;
        if (app.jettedT > 0.5f) app.flags |= App::F_JETTED;
    }

}

// Sliding fast kicks up the ground in front of the boots (clods of it, in its colour).
static void slideDust(const Astronaut& a, Vec2 vel, float timeScale) {
    if (!a.sliding) return;
    float speed = vel.length();
    if (speed < 0.8f || fxRand() > std::min(1.0f, (speed - 0.6f) * 0.35f) * timeScale) return;
    const Planet& p = dominantPlanet();
    Vec2 up = (a.pos - p.center).normalize(), fwd = Vec2(-up.y, up.x) * (float)a.facing;
    Vec2 at = a.pos - up * NearField::WALK_DROP + fwd * 15.0f;
    float g[3];
    p.groundTone(a.pos - up * 6.0f, g);
    const float col[3] = {g[0] * 0.85f, g[1] * 0.85f, g[2] * 0.85f};
    Vec2 v = fwd * (speed * (0.7f + 0.5f * fxRand())) + up * (0.35f + 0.6f * fxRand());
    spawnParticle(at, v, 0.35f + 0.25f * fxRand(), 0.7f + 0.7f * fxRand(), col, 7);
}
static void slideDust(float timeScale) { slideDust(app.astronaut, app.astronaut.vel, timeScale); }

// One step for the herd; a cow that reaches the hatch is cargo.
static void updateCows(float timeScale) {
    for (Cow& cow : app.cows) {
        if (cow.update(homePlanet(), app.lander, app.cargo, maxCargo(), timeScale)) {
            app.cargo += 1;
            notice("A cow in the hold (" + std::to_string(app.cargo) + " of " + std::to_string(maxCargo()) +
                   "): the locals buy them");
        }
    }
}

// Decide each frame whether each loose cow is inside the active beam cone and
// pull it in (ported from lander.js abduct()). Returns nothing; cows transition
// their own state and report stowing back through update().
static void runBeamGrab() {
    Lander& l = app.lander;
    bool canGrab = l.beamOn && app.cargo < maxCargo();
    for (Cow& cow : app.cows) {
        if (cow.state == Cow::State::Stowed) continue;
        bool inBeam = false;
        if (canGrab) {
            bool close = dist(l.pos.x, l.pos.y, cow.pos.x, cow.pos.y) < 50.0f;
            inBeam = pointInTriangle(cow.pos, l.beamA, l.beamB, l.beamC) || close;
        }
        if (inBeam) cow.abduct();
        else cow.drop();
    }
}

// An angle brought into -180..180 (whatever its size or sign).
static float wrapDeg(float a) { return a - 360.0f * floorf((a + 180.0f) / 360.0f); }

// How far a point is above a world's ball (not its hills: this is for telling
// which world a ship is at, from far off).
static float aboveBall(const Planet& p, Vec2 at) {
    return std::max(0.0f, dist(at.x, at.y, p.center.x, p.center.y) - p.baseRadius);
}

// The world a flying ship's view is turned to, given the one it is turned to
// now. That one is kept all the way across open space. Another takes over
// only when the ship has come to it:
//  - it is within one radius of that world's ground (the world fills the
//    screen by then: turning to it is plainly the view levelling with it); or
//  - it is flying INTO that world (on a line that meets it), is under twelve
//    seconds out, and within three radii of its ground: a ship coming straight
//    in gets the turn early enough to brake by it.
// A world merely passed does not take the view (a ship leaving a planet two
// radii from its moon used to have the view swing a quarter turn to the moon
// and back). In both cases the ship must be half again nearer that world's
// ground than the ground of the one in hand: a moon is always close to its
// planet, and the margin keeps a ship between the two from turning the view
// back and forth.
static int viewBodyInFlight(int now, Vec2 at, Vec2 vel) {
    float mine = aboveBall(app.planets[now], at);
    int best = now;
    float bestAlt = 1e30f;
    for (int i = 0; i < (int)app.planets.size(); i++) {
        const Planet& p = app.planets[i];
        if (p.isSun || i == now) continue;
        float alt = aboveBall(p, at);
        if (alt * 1.5f >= mine || alt >= bestAlt) continue;
        bool here = alt < p.baseRadius;
        if (!here && alt < p.baseRadius * 3.0f) {
            Vec2 to = p.center - at, rel = vel - p.orbitVel;
            float d = to.length(), speed = rel.length();
            if (d > 1.0f && speed > 1e-3f) {
                float closing = rel.dot(to) / d;                            // units a frame
                float miss = fabsf(to.x * rel.y - to.y * rel.x) / speed;    // how near its middle that line passes
                here = closing > 0.0f && miss < p.baseRadius * 1.2f && alt < closing * 60.0f * 12.0f;
            }
        }
        if (here) { bestAlt = alt; best = i; }
    }
    return best;
}

static void updateView(float timeScale) {
    View& v = app.view;
    const Planet& body = dominantPlanet();

    Vec2 focusPos = playerPos();
    // The astronaut simulates in the body's co-moving frame, so their world
    // velocity is that plus the body's orbital motion.
    Vec2 focusVel = app.spacewalking ? app.astronaut.vel + body.orbitVel : app.lander.vel;

    // Altitude above the ground under the player — the true terrain, averaged
    // over a ~1400-unit stretch so flying across a jagged range doesn't pump
    // the zoom. (Not the spherical base radius: that put a ship parked on a
    // mountain "high up", and made airless bodies — which have no atmosphere
    // band to interpolate across — zoom wildly on touchdown.)
    float d = dist(focusPos.x, focusPos.y, body.center.x, body.center.y);
    float ang = atan2d(focusPos.y - body.center.y, focusPos.x - body.center.x);
    float stepDeg = (700.0f / 3.0f) / (body.baseRadius > 1.0f ? body.baseRadius : 1.0f) * RAD2DEG;
    float ground = 0.0f;
    // (Over water the surface is the ground: afloat is not "high up".)
    for (int k = -3; k <= 3; k++) ground += body.visibleRadius(ang + k * stepDeg);
    ground /= 7.0f;
    float alt = d - ground;
    if (alt < 0) alt = 0;
    app.camAlt += (alt - app.camAlt) * 0.12f * timeScale;
    app.camGround = ground;

    // One framing rule from the ground to deep space: hold the ground zoom
    // while low, then pull back just fast enough that the surface stays
    // `cameraFraming` screen-heights below the ship. The horizon never leaves
    // the frame on the way up or down, and you watch it curve as you climb.
    float gz = gDebug.cameraGroundZoom;
    float framingPx = app.height * gDebug.cameraFraming;
    // In flight that is the nearest ground of ANY world, not only of the one
    // that pulls hardest. Which one pulls hardest changes hands on the way
    // from world to world (for a moon, not until the ship is nearly down: its
    // planet out-pulls it until then), and the altitude jumped with it, and
    // the zoom after it.
    float zoomAlt = alt;
    if (app.state == PLAYING && !app.spacewalking)
        for (const Planet& p : app.planets) {
            if (p.isSun || &p == &body) continue;
            zoomAlt = std::min(zoomAlt, std::max(0.0f, dist(focusPos.x, focusPos.y, p.center.x, p.center.y) - p.maxSurfaceRadius()));
        }
    float targetScale = framingPx / (zoomAlt > 1.0f ? zoomAlt : 1.0f);
    if (targetScale > gz) targetScale = gz;
    // Speed look-ahead: never so close that the next `cameraSpeedLook` seconds
    // of travel (relative to the world you're at) run off the screen. Standing
    // or walking leaves the ground zoom alone; a ship coming in fast, or
    // skimming the surface, gets a wider view and closes in as it slows.
    if (gDebug.cameraSpeedLook > 0.0f) {
        float relSpeed = (focusVel - body.orbitVel).length();       // world units / frame
        float travel = relSpeed * 60.0f * gDebug.cameraSpeedLook;   // world units in that time
        float speedScale = app.height / (travel > 1.0f ? travel : 1.0f);
        if (targetScale > speedScale) targetScale = speedScale;
    }
    // Deep-space floor: low enough that cruising between bodies keeps the
    // whole neighborhood in frame.
    if (targetScale < 0.0008f) targetScale = 0.0008f;
    // Stand still on foot for a few seconds and the camera eases back to
    // show more of the place; it comes in again as soon as you move. (The
    // user's note, 2026-11-30: "When you stand still after a few second the
    // camera should slowly zoom out. until you start moving again.")
    {
        const Astronaut& a = app.astronaut;
        float secs = timeScale / 60.0f;
        bool still = app.spacewalking && !app.mapMode && !app.titleOpen && app.tradePost < 0 && !gifting() &&
                     a.vel.length() < 0.35f && !Input::isMouseDown() && app.swordT < 0.0f && !app.aimStick;
        app.idleFor = still ? app.idleFor + secs : 0.0f;
        float want = app.idleFor > gDebug.idleAfter ? std::min(1.0f, std::max(0.2f, gDebug.idleZoom)) : 1.0f;
        // Out slowly, back in quickly.
        app.idleZoom += (want - app.idleZoom) * (1.0f - expf(-secs / (want < app.idleZoom ? 5.0f : 0.45f)));
        targetScale *= app.idleZoom;
    }
    targetScale *= v.userZoom;
    if (gifting()) targetScale *= GIFT_ZOOM;     // (the blade, given: in close)

    Vec2 target = focusPos;
    if (app.mapMode) {
        // System map: frame every orbit around the star.
        float fit = (app.width < app.height ? app.width : app.height) * 0.46f;
        targetScale = fit / systemReach();
        target = app.planets[app.sunIdx].center;
        focusVel = Vec2(0, 0);
    } else {
        // Horizon on the lower third: near the ground the camera looks a
        // little above the ship, so the sky gets most of the frame and the
        // rock cross-section below the surface gets less. Eases back to
        // centered by the altitude where the zoom starts pulling out.
        float knee = framingPx / (gz > 1e-4f ? gz : 1e-4f);
        float drop = gDebug.cameraHorizon * (1.0f - smoothstepf(0.0f, knee, alt));
        Vec2 up = (focusPos - body.center).normalize();
        target = focusPos + up * (drop * app.height / (v.scale > 1e-6f ? v.scale : 1e-6f));
    }

    v.scale += (targetScale - v.scale) * View::ZOOM_EASE * timeScale;

    // Velocity-predictive follow so easing only corrects displacement: first
    // advance the focus by the target's own motion, THEN ease out whatever
    // offset is left. (Easing against the un-advanced focus, as this used to,
    // leaves the camera a full frame of motion ahead of the target forever —
    // invisible while worlds stood still, but a planet now travels ~60 units a
    // frame along its orbit, which put the player visibly off-center when
    // zoomed in.)
    v.focusX += focusVel.x * timeScale;
    v.focusY += focusVel.y * timeScale;
    v.focusX += (target.x - v.focusX) * View::FOLLOW_EASE * timeScale;
    v.focusY += (target.y - v.focusY) * View::FOLLOW_EASE * timeScale;

    // Roll so that the pull of the world the view is turned to points
    // screen-down (a single body, so standing on a moon doesn't tilt toward
    // the planet pulling from afar). The system map levels out instead.
    //
    // On foot or landed, that world is the one you are on. In flight it is
    // the last one the ship was close to, kept all the way across open space:
    // the view turns to another only when the ship comes to it
    // (viewBodyInFlight), and then it swings round over a few seconds.
    // (It used to follow whichever world pulled hardest, frame by frame.
    // Between two worlds that changes hands, and the view spun half a turn in
    // half a second, in the middle of nowhere: the world ahead went from the
    // top of the screen to the bottom, and a world passed on the way could
    // take the view for itself. Found 2026-12-03 while chasing a report that
    // turned out to be the Sun Angle pin, which see in the frame loop.)
    {
        bool flying = app.state == PLAYING && !app.spacewalking;
        // (A roll that is not the one set here last frame was set from
        // outside: a new start, a parked ship, a dev hook. Take it as it is.)
        bool fresh = app.camBody < 0 || app.camBody >= (int)app.planets.size() ||
                     app.planets[app.camBody].isSun || v.rotation != app.rollShown;
        int turnTo = fresh || !flying ? app.dominantIdx : viewBodyInFlight(app.camBody, focusPos, app.lander.vel);
        auto rollFor = [&](int idx) {
            Vec2 g = app.lander.gravityAt(app.planets[idx], focusPos);
            return g.lengthSq() > 1e-12f ? 90.0f - atan2d(g.y, g.x) : v.rotation;
        };
        // What is left of a swing, in degrees: it is laid over the roll that
        // follows the world, and eases out to nothing.
        auto swingLeft = [&]() {
            if (app.rollSwingLen <= 0.0f || app.rollSwingT >= app.rollSwingLen) return 0.0f;
            return app.rollSwing * (1.0f - smoothstepf(0.0f, app.rollSwingLen, app.rollSwingT));
        };
        float roll = v.rotation - swingLeft();
        if (fresh) {
            app.camBody = turnTo;
            app.rollSwingLen = 0.0f;
            roll = v.rotation;
        } else if (turnTo != app.camBody) {
            // Handed over: the roll goes to the new world at once, and the
            // swing carries the view round to it from where it is now (a
            // half turn takes three seconds).
            app.camBody = turnTo;
            app.rollSwing = wrapDeg(v.rotation - rollFor(turnTo));
            roll = v.rotation - app.rollSwing;
            app.rollSwingT = 0.0f;
            app.rollSwingLen = 1.2f + 1.8f * fabsf(app.rollSwing) / 180.0f;
        }
        float targetRot = app.mapMode ? 0.0f : rollFor(app.camBody);
        // (wrapDeg, not fmod. The roll is never wound back, so going round a
        // world one way, or a couple of trips, leaves it more than a turn
        // and a half past its target's number: then fmod was handed a
        // negative, gave a negative back, and the view whirled a whole turn
        // the wrong way. Once every lap, from a lap and three quarters on.)
        roll += wrapDeg(targetRot - roll) * View::ROLL_EASE * timeScale;
        app.rollSwingT += timeScale / 60.0f;
        v.rotation = roll + swingLeft();
        app.rollShown = v.rotation;
    }

    // Nav overlay fades in once worlds have shrunk to specks.
    float navTarget = 1.0f - smoothstepf(0.0035f, 0.0070f, v.scale);
    app.navAlpha += (navTarget - app.navAlpha) * 0.15f * timeScale;
}

// Manual zoom: scroll wheel (exponential, constant ratio per notch) plus
// +/- keys for held continuous zoom. Layered on the automatic framing via
// view.userZoom, clamped so the ship can't be lost off-screen.
static void updateZoom(float timeScale) {
    View& v = app.view;
    float wd = Input::getWheelDelta();
    if (wd != 0.0f) {
        v.userZoom *= expf(-wd * View::USER_ZOOM_SENSITIVITY);
        Input::resetWheelDelta();
    }
    float k = 0.0f;
    if (Input::isKeyDown(187) || Input::isKeyDown(107)) k += 1.0f; // '=' / numpad +
    if (Input::isKeyDown(189) || Input::isKeyDown(109)) k -= 1.0f; // '-' / numpad -
    if (k != 0.0f) v.userZoom *= expf(k * View::USER_ZOOM_KEY_RATE * timeScale);

    if (v.userZoom < View::USER_ZOOM_MIN) v.userZoom = View::USER_ZOOM_MIN;
    if (v.userZoom > View::USER_ZOOM_MAX) v.userZoom = View::USER_ZOOM_MAX;
}

// Reference body for the trajectory aid: whichever body pulls hardest on the
// ship, the star included. Near a world the path is drawn as seen from that
// world (a moving planet's frame — the only frame in which "will I hit it?"
// reads directly); out in open space it is the star's frame.
static int trajectoryFrame() {
    int best = app.sunIdx;
    float bestG = -1.0f;
    for (int i = 0; i < (int)app.planets.size(); i++) {
        const Planet& pl = app.planets[i];
        float dx = pl.center.x - app.lander.pos.x, dy = pl.center.y - app.lander.pos.y;
        float distSq = dx * dx + dy * dy;
        if (distSq < 1.0f) distSq = 1.0f;
        float g = pl.gravity / distSq;
        if (g > bestG) { bestG = g; best = i; }
    }
    return best;
}

// Predicted coast path, drawn as a fading line that thins/fades along its
// length. Width is kept ~constant on screen by dividing by the view scale.
// If the path passes close to (or ends on) another world, a ghost ring marks
// where that world will be at that moment — it is moving too, so the place to
// aim is ahead of where it is now.
static void drawTrajectory() {
    Renderer2D& r = app.renderer;
    app.lander.predictTrajectory(app.planets, trajectoryFrame(), app.trajectory, app.encounter);
    const auto& pts = app.trajectory;
    int n = (int)pts.size();
    if (n < 2) return;
    float px = 1.0f / app.view.scale;
    float w = 1.6f * px;
    for (int i = 0; i + 1 < n; i++) {
        // Gentle fade so the far end of the arc stays visible (brightest at ship).
        float fade = 1.0f - 0.6f * ((float)i / n);
        r.fill(0.72f, 0.85f, 1.0f, 0.5f * fade);
        r.line(pts[i].x, pts[i].y, pts[i + 1].x, pts[i + 1].y, w);
    }

    const Lander::Encounter& e = app.encounter;
    if (e.body < 0 || e.body >= (int)app.planets.size()) return;
    const Planet& b = app.planets[e.body];
    // Only worth a ghost if the world will have MOVED by then; otherwise the
    // ring would just sit on top of the real thing.
    if (dist(e.bodyPos.x, e.bodyPos.y, b.center.x, b.center.y) < b.baseRadius * 0.75f) return;
    float ringR = b.baseRadius > 7.0f * px ? b.baseRadius : 7.0f * px;
    const int segs = 48;
    r.fill(b.look.sig[0], b.look.sig[1], b.look.sig[2], e.impact ? 0.85f : 0.55f);
    for (int i = 0; i < segs; i += 2) {   // dashed ring
        float a0 = (float)i / segs * 360.0f, a1 = (float)(i + 1) / segs * 360.0f;
        r.line(e.bodyPos.x + cosd(a0) * ringR, e.bodyPos.y + sind(a0) * ringR,
               e.bodyPos.x + cosd(a1) * ringR, e.bodyPos.y + sind(a1) * ringR, 1.6f * px);
    }
    if (!e.impact) {
        // Closest-approach tick on the path.
        r.fill(0.72f, 0.85f, 1.0f, 0.8f);
        r.circle(e.shipPos.x, e.shipPos.y, 3.2f * px, 12);
    }
}

// The visible star: a bright core disc inside a stacked additive corona (port
// of the p5 sun corona), drawn in world space at the actual sun body so the
// light direction, the sky shading, and the thing you see all agree. A small
// screen-pixel floor keeps it visible as a glint from across the system.
static void drawSun(const Mat3& viewMat) {
    const Planet& sun = app.planets[app.sunIdx];
    float worldPerPx = 1.0f / app.view.scale;
    float coreR = sun.baseRadius * 0.95f;
    if (coreR < 3.0f * worldPerPx) coreR = 3.0f * worldPerPx;   // distant glint
    Renderer2D& r = app.renderer;
    r.begin(viewMat, app.width, app.height);
    r.setBlend(Renderer2D::Blend::Additive);
    // Corona: layered warm discs, pow-curved so the glow hugs the core.
    const int layers = 10;
    float outer = coreR * 2.1f;
    for (int i = 0; i < layers; i++) {
        float linear = (float)i / (layers - 1);
        float tt = powf(linear, 2.5f);
        float rad = outer - (outer - coreR) * tt;
        r.fill(sun.look.sig[0], sun.look.sig[1], sun.look.sig[2], 14.0f / 255.0f);
        r.circle(sun.center.x, sun.center.y, rad, 48);
    }
    // Core: the star's color pushed most of the way to white-hot.
    r.fill(sun.look.sig[0] * 0.3f + 0.7f, sun.look.sig[1] * 0.3f + 0.7f,
           sun.look.sig[2] * 0.3f + 0.7f, 1.0f);
    r.circle(sun.center.x, sun.center.y, coreR, 48);
    r.setBlend(Renderer2D::Blend::Normal);
    r.end();
}

// Lazy destructible fields: only the planet you're near keeps a live density
// grid (memory is O(radius^2) per field). Engage when the player closes within
// ~1.5x the body's sky bound, release the old one when switching; recorded digs
// replay on the next visit. Hysteresis (engage at 1.5x, keep until someone else
// engages) avoids thrash at the boundary.
static void updateActiveField() {
    Vec2 sp = app.spacewalking ? app.astronaut.pos : app.lander.pos;
    int want = app.activeFieldIdx;
    float bestD = 1e30f;
    for (int i = 0; i < (int)app.planets.size(); i++) {
        const Planet& p = app.planets[i];
        if (p.isSun) continue;
        float d = dist(sp.x, sp.y, p.center.x, p.center.y);
        float engage = (p.maxSurfaceRadius() > p.atmosphereOuterRadius()
                            ? p.maxSurfaceRadius() : p.atmosphereOuterRadius()) * 1.5f;
        if (d < engage && d < bestD) { bestD = d; want = i; }
    }
    if (want == app.activeFieldIdx) return;

    if (app.activeFieldIdx >= 0) {
        app.planets[app.activeFieldIdx].releaseField();
        uploadTerrainLUT(app.activeFieldIdx);   // LUT falls back to the analytic shape
    }
    app.activeFieldIdx = want;
    if (want >= 0) {
        app.planets[want].ensureField();        // seeds grid + replays recorded digs
        uploadFieldTexture();
        uploadTerrainLUT(want);
    }
}

// Far-view stand-in for the ship: a bright, blinking bluish-green beacon echoing
// the hull's glowing cockpit/core, so the ship is findable when its sprite would
// be a sub-pixel speck. Screen-constant size; additive layers for the glow.
static void drawShipBeacon() {
    Renderer2D& r = app.renderer;
    float s = 1.0f / app.view.scale;                 // world units per screen px
    float blink = 0.45f + 0.55f * sind(app.lander.anim * 8.0f);  // ~0.75s cycle
    Vec2 p = app.lander.pos;

    r.setBlend(Renderer2D::Blend::Additive);
    r.fill(0.30f, 1.0f, 0.78f, 0.22f * blink + 0.05f);
    r.circle(p.x, p.y, 17.0f * s, 22);
    r.fill(0.40f, 1.0f, 0.86f, 0.40f * blink + 0.10f);
    r.circle(p.x, p.y, 9.0f * s, 18);
    r.fill(0.82f, 1.0f, 0.95f, 0.55f + 0.45f * blink);
    r.circle(p.x, p.y, 4.5f * s, 14);
    r.setBlend(Renderer2D::Blend::Normal);
}

// Red heading arrow at the ship, pointing along the nose. Sized in screen
// pixels (÷ view.scale) so it stays readable when the ship is a distant speck.
static void drawHeadingArrow() {
    Renderer2D& r = app.renderer;
    Vec2 nose = app.lander.noseDir();
    Vec2 perp(-nose.y, nose.x);
    float s = 1.0f / app.view.scale;          // world units per screen pixel
    Vec2 tip = app.lander.pos + nose * (20.0f * s);
    Vec2 hl  = tip - nose * (12.0f * s) + perp * (14.0f * s);
    Vec2 hr  = tip - nose * (12.0f * s) - perp * (14.0f * s);

    r.setBlend(Renderer2D::Blend::Additive);
    r.fill(1.0f, 1.0f, 1.0f, 0.15f);   // outer halo
    r.line(tip.x, tip.y, hl.x, hl.y, 7.0f * s);
    r.line(tip.x, tip.y, hr.x, hr.y, 7.0f * s);
    r.fill(1.0f, 1.0f, 1.0f, 0.45f);   // mid glow
    r.line(tip.x, tip.y, hl.x, hl.y, 3.5f * s);
    r.line(tip.x, tip.y, hr.x, hr.y, 3.5f * s);
    r.fill(1.0f, 1.0f, 1.0f, 0.95f);   // bright core
    r.line(tip.x, tip.y, hl.x, hl.y, 1.5f * s);
    r.line(tip.x, tip.y, hr.x, hr.y, 1.5f * s);
    r.setBlend(Renderer2D::Blend::Normal);
}

// Soft elliptical ground shadow under an entity: projected radially onto the
// terrain, oriented along the local tangent, slid away from the sun as the
// caster rises, and faded out with altitude. The grounding cue that makes a
// hovering/landed sprite read as sitting ON the surface instead of pasted on
// the silhouette rim.
static void drawBlobShadow(const Planet& p, Vec2 pos, float size, float maxAlt, Vec2 toSun) {
    float dx = pos.x - p.center.x, dy = pos.y - p.center.y;
    float distC = sqrtf(dx * dx + dy * dy);
    if (distC < 1.0f) return;
    float ang = atan2d(dy, dx);
    float surfR = p.visibleRadius(ang);      // shadows fall on water as on ground
    float alt = distC - surfR;
    if (alt < 0.0f) alt = 0.0f;
    if (alt > maxAlt) return;

    Vec2 outward(cosd(ang), sind(ang));
    Vec2 tangent(-outward.y, outward.x);
    // No sun, no shadow: fade with the same terminator ramp as the body.
    float sunDot = outward.x * toSun.x + outward.y * toSun.y;
    float lit = smoothstepf(-gDebug.nightSoftness, gDebug.nightSoftness, sunDot);
    if (lit <= 0.02f) return;

    // Slide along the ground away from the sun as the caster rises (clamped so
    // a high hover doesn't push the shadow absurdly far).
    float lateral = -(tangent.x * toSun.x + tangent.y * toSun.y);
    float radial = sunDot < 0.3f ? 0.3f : sunDot;
    float shift = lateral / radial * alt;
    float maxShift = size * 3.0f;
    if (shift > maxShift) shift = maxShift;
    if (shift < -maxShift) shift = -maxShift;

    float fade = 1.0f - alt / maxAlt;
    float rx = size * (1.0f + (alt / maxAlt) * 0.9f);   // spreads as it rises
    // Ground-plane ellipse language: every circle lying on the ground (shadows,
    // pads, craters, splats) keeps height ~64% of width — a ~40 degree view
    // angle above the surface (sin 40). The contact point sits one ellipse
    // half-height BELOW the terrain silhouette line, so the ground reads as
    // extending toward the viewer in front of whatever stands on it.
    float ry = rx * GROUND_DROP;
    float a = 0.42f * fade * fade * lit;

    Renderer2D& r = app.renderer;
    float drop = size * GROUND_DROP;   // contact point below the silhouette line
    Vec2 ground(p.center.x + outward.x * (surfR - drop),
                p.center.y + outward.y * (surfR - drop));
    r.pushMatrix();
    r.translate(ground.x + tangent.x * shift, ground.y + tangent.y * shift);
    r.rotate(ang + 90.0f);   // local +x along the surface tangent
    // One smooth shadow: a flat dark core that fades continuously to nothing
    // at the rim (gradient ring of triangleV pairs), instead of stacked
    // ellipses whose alpha steps read as concentric circles.
    {
        const int N = 24;
        const float coreK = 0.45f;   // flat core radius as a fraction of rx/ry
        Renderer2D::Color dark{0, 0, 0, a};
        Renderer2D::Color clear{0, 0, 0, 0};
        Vec2 c(0, 0);
        for (int i = 0; i < N; i++) {
            float a0 = (float)i / N * 6.2831853f;
            float a1 = (float)(i + 1) / N * 6.2831853f;
            Vec2 in0(cosf(a0) * rx * coreK, sinf(a0) * ry * coreK);
            Vec2 in1(cosf(a1) * rx * coreK, sinf(a1) * ry * coreK);
            Vec2 out0(cosf(a0) * rx, sinf(a0) * ry);
            Vec2 out1(cosf(a1) * rx, sinf(a1) * ry);
            r.triangleV(c, dark, in0, dark, in1, dark);          // core wedge
            r.triangleV(in0, dark, out0, clear, out1, clear);    // fade ring
            r.triangleV(in0, dark, out1, clear, in1, dark);
        }
    }
    r.popMatrix();
}

// Ground shadows for everything that walks or flies near the surface. Must run
// inside an active renderer batch, before the entities themselves. Cows live on
// the home planet; the ship/astronaut shadow falls on whichever body dominates.
static void drawEntityShadows() {
    Vec2 sunW = sunWorldPos();
    Vec2 toSunHome = (sunW - homePlanet().center).normalize();
    for (const Cow& cow : app.cows) {
        if (cow.state == Cow::State::Stowed) continue;
        // (Not for one that has dropped into a hole — same reason as the
        // astronaut's, below.)
        const Planet& hp = homePlanet();
        float below = hp.surfaceRadius(atan2d(cow.pos.y - hp.center.y, cow.pos.x - hp.center.x)) -
                      dist(cow.pos.x, cow.pos.y, hp.center.x, hp.center.y);
        if (below > Cow::STAND_UP) continue;
        drawBlobShadow(hp, cow.pos, 14.0f, 320.0f, toSunHome);
    }
    const Planet& dom = dominantPlanet();
    Vec2 toSunDom = (sunW - dom.center).normalize();
    if (!(gShipBlown && app.state == CRASHED))       // (nothing is left standing to cast one)
        drawBlobShadow(dom, app.lander.pos, app.lander.radius * SHIP_SHADOW, 650.0f, toSunDom);
    if (app.spacewalking) {
        // Not when they are down a hole: the shadow is projected onto the
        // terrain's outline, which would put it on the ground above them.
        const Vec2 ap = app.astronaut.pos;
        float below = dom.surfaceRadius(atan2d(ap.y - dom.center.y, ap.x - dom.center.x)) -
                      dist(ap.x, ap.y, dom.center.x, dom.center.y);
        // Nor when they are in over the knees: no shadow on the water from
        // someone standing in it.
        // Nor over dirt somebody built: it would fall on the ground under it.
        bool onBuilt = false;
        if (dom.carve.anyFill()) {
            Vec2 down = (dom.center - ap).normalize();
            for (float t = 0.0f; t <= -below + 4.0f && !onBuilt; t += 5.0f) onBuilt = dom.builtAt(ap + down * t) > 0.0f;
        }
        if (below < 12.0f && app.astronaut.wet < 0.4f && !onBuilt)
            drawBlobShadow(dom, ap, Astronaut::RADIUS * 1.7f, 320.0f, toSunDom);
    }
}

// Distant ridge silhouettes: haze-tinted mountain ranges that follow a
// fraction of the player's surface angle, so in screen space the horizon
// slides with you but slower than the foreground — depth without a second
// camera. Drawn AFTER the atmosphere pass (the daytime sky is opaque above the
// terrain, so anything earlier is painted over — this is where p5 drew them
// too). Each segment is clipped per-vertex to the band between the real
// terrain silhouette and the ridge line, so only the slivers cresting the
// horizon render and the planet face / entities are never covered. Per-vertex
// shading: night darkening plus an ember-warm sunset band at the terminator.
// Long cast shadows from terrain peaks. Over a window around the view we run a
// 1D horizon sweep: marching away from the sun along the surface, a running
// "shadow ceiling" drops by the sun's apparent slope each step and is lifted by
// any peak; ground below the ceiling is in that peak's shadow. The shadowed
// angular sectors are darkened from the silhouette down, so low-sun ranges throw
// long shadows across the valleys behind them — a strong 3D + time-of-day cue.
static void drawTerrainShadows(const Mat3& viewMat) {
    const Planet& p = dominantPlanet();
    if (p.isSun) return;
    float strength = surfaceDressing();
    if (strength <= 0.01f) return;

    Vec2 focus = playerPos();
    float viewAngle = atan2d(focus.y - p.center.y, focus.x - p.center.x);
    Vec2 toSun = (sunWorldPos() - p.center).normalize();
    float sunAng = atan2d(toSun.y, toSun.x);

    // Sun geometry at the player: radial (elevation) and tangential components.
    Vec2 up(cosd(viewAngle), sind(viewAngle));
    Vec2 tang(-up.y, up.x);
    float sunRadial = up.x * toSun.x + up.y * toSun.y;       // elevation
    float sunTang = tang.x * toSun.x + tang.y * toSun.y;     // along +angle
    if (sunRadial <= 0.05f) return;                          // sun ~down: skip
    if (fabsf(sunTang) < 0.10f) return;                      // sun overhead: no long cast
    float sunSlope = sunRadial / fabsf(sunTang);             // rise per arc length

    // Sample a window around the view; sweep AWAY from the sun.
    const float span = 36.0f;                                // degrees each side
    const int M = 240;
    float dAng = (2.0f * span) / M;                          // deg per step
    float ds = (dAng * 3.14159265f / 180.0f) * p.baseRadius; // arc length per step
    float sunRel = sunAng - viewAngle;
    while (sunRel > 180.0f) sunRel -= 360.0f;
    while (sunRel < -180.0f) sunRel += 360.0f;
    int dirSign = (sunRel > 0.0f) ? +1 : -1;

    static float hbuf[M + 1];
    static float sf[M + 1];
    static float ang[M + 1];
    for (int i = 0; i <= M; i++) {
        ang[i] = viewAngle - span + dAng * i;
        hbuf[i] = p.surfaceRadius(ang[i]) - p.baseRadius;
    }
    // Sweep from the sun-ward end toward the far end.
    int start = dirSign > 0 ? M : 0;
    int end   = dirSign > 0 ? -1 : M + 1;
    int step  = dirSign > 0 ? -1 : +1;
    float ceiling = -1e30f;
    for (int i = start; i != end; i += step) {
        ceiling -= sunSlope * ds;
        if (hbuf[i] >= ceiling) { ceiling = hbuf[i]; sf[i] = 0.0f; }
        else sf[i] = (ceiling - hbuf[i]) / (p.noiseIntensity * 0.45f);
        if (sf[i] > 1.0f) sf[i] = 1.0f;
    }

    float skirtR = p.baseRadius * 0.90f;
    Renderer2D& r = app.renderer;
    r.begin(viewMat, app.width, app.height);
    for (int i = 0; i < M; i++) {
        float a1 = ang[i], a2 = ang[i + 1];
        float lit1 = smoothstepf(0.0f, gDebug.nightSoftness, cosd(a1) * toSun.x + sind(a1) * toSun.y);
        float lit2 = smoothstepf(0.0f, gDebug.nightSoftness, cosd(a2) * toSun.x + sind(a2) * toSun.y);
        float al1 = sf[i] * 0.42f * lit1 * strength;
        float al2 = sf[i + 1] * 0.42f * lit2 * strength;
        if (al1 < 0.004f && al2 < 0.004f) continue;
        float rt1 = p.surfaceRadius(a1), rt2 = p.surfaceRadius(a2);
        Renderer2D::Color c1{0.04f, 0.05f, 0.09f, al1}, c2{0.04f, 0.05f, 0.09f, al2};
        Vec2 t1(p.center.x + cosd(a1) * rt1, p.center.y + sind(a1) * rt1);
        Vec2 t2(p.center.x + cosd(a2) * rt2, p.center.y + sind(a2) * rt2);
        Vec2 b1(p.center.x + cosd(a1) * skirtR, p.center.y + sind(a1) * skirtR);
        Vec2 b2(p.center.x + cosd(a2) * skirtR, p.center.y + sind(a2) * skirtR);
        r.triangleV(b1, c1, t1, c1, t2, c2);
        r.triangleV(b1, c1, t2, c2, b2, c2);
    }
    r.end();
}

// "Behind the mountains" clipping. The ridge layers are translucent on purpose
// — letting the sky tint them is what makes a range read as far away — but a
// mountain is still solid: nothing behind it may show through. drawRidges
// marks every pixel a ridge layer covers in the stencil buffer; whatever is
// drawn between these two calls (sky bodies, the far cloud band, shooting
// stars) is kept out of those pixels. The sky still shows through the layers,
// because it was drawn before them — only the things BEHIND them are cut.
static void beginBehindRidges() {
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_EQUAL, 0, 0xFF);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
}
static void endBehindRidges() { glDisable(GL_STENCIL_TEST); }

// The other worlds of the system, hanging in the sky. Seen from the ground the
// real bodies are far off-screen (the nearest is tens of screens away), so each
// is projected onto a sky dome around the player: its TRUE direction in the
// plane is kept, only the distance is compressed. A body straight overhead sits
// near the top of the frame; one near the horizon sits low to the side, and as
// it sets it slides behind the ridges and the terrain. Because the star goes on
// the same dome, sunrise and sunset happen where the lighting says they do: the
// disc touches the horizon exactly when the terminator reaches you.
//
// Size follows the real angular size (radius / distance), so a moon's parent
// planet looms and a far neighbor is a small disc.
//
// Only the SUNLIT part of a world is drawn — like the Moon in our own sky, the
// unlit part is simply not visible. The shape is a true phase: full when the
// world is opposite the star, a thin crescent when it is nearly between you
// and the star, with the bright limb pointing at the star's place in the sky.
// One flat tone (the art style's flat fields); no outline around the dark side.
//
// occluders = true is the pre-sky pass: each world's whole disc in black,
// drawn over the starfield before the sky goes on. Against black space that is
// invisible, but it stops stars shining through the unlit part of a crescent.
//
// Purely visual; fades out with the rest of the surface dressing as the real
// bodies come into view.
static void drawSkyBodies(const Mat3& viewMat, bool occluders = false) {
    const Planet& here = dominantPlanet();
    if (here.isSun) return;
    float strength = surfaceDressing();
    if (strength <= 0.01f) return;

    Vec2 focus = playerPos();
    Vec2 up = (focus - here.center).normalize();
    Vec2 sunW = sunWorldPos();
    Vec2 toSunHere = (sunW - here.center).normalize();
    // Daylight washes the worlds out; the star itself only shows by day.
    float day = here.atmosphere ? smoothstepf(-0.20f, 0.30f, up.dot(toSunHere)) : 0.0f;

    float W = (float)app.width, H = (float)app.height;
    Vec2 pc = viewMat.transform(focus);                 // player, clip space
    float rot = app.view.rotation;
    const float domeX = 0.44f * W, domeY = 0.52f * H;   // dome radii, px
    // Where a world direction lands on the dome, in px from the player (+y down).
    auto domePos = [&](Vec2 target) {
        float sAng = atan2d(target.y - focus.y, target.x - focus.x) + rot;
        return Vec2(cosd(sAng) * domeX, sind(sAng) * domeY);
    };
    Vec2 sunDome = domePos(sunW);

    // Far-to-near so a near body overlaps a far one.
    int order[SHADER_MAX_PLANETS + 6];
    float dists[SHADER_MAX_PLANETS + 6];
    int count = 0;
    for (int i = 0; i < (int)app.planets.size() && count < SHADER_MAX_PLANETS + 6; i++) {
        if (i == app.dominantIdx) continue;
        const Planet& b = app.planets[i];
        float dd = dist(focus.x, focus.y, b.center.x, b.center.y);
        int j = count++;
        while (j > 0 && dists[j - 1] < dd) { dists[j] = dists[j - 1]; order[j] = order[j - 1]; j--; }
        dists[j] = dd; order[j] = i;
    }

    // Own begin/end: a screen-space batch left pending is DISCARDED by the next
    // begin(), so every screen-space pass must flush itself.
    Renderer2D& r = app.renderer;
    r.begin(viewMat, app.width, app.height);
    r.beginScreenSpace();
    for (int oi = 0; oi < count; oi++) {
        const Planet& b = app.planets[order[oi]];
        float dd = dists[oi];
        if (dd < 1.0f) continue;
        Vec2 dp = domePos(b.center);
        float rpx = 0.7f * H * b.baseRadius / dd;
        if (b.isSun) rpx *= 0.45f;
        if (rpx < 2.5f) rpx = 2.5f;
        if (rpx > 0.22f * H) rpx = 0.22f * H;
        if (dp.y > rpx * 3.0f + 0.1f * H) continue;      // well below the horizon
        float cx = pc.x + dp.x * 2.0f / W, cy = pc.y - dp.y * 2.0f / H;
        float rx = rpx * 2.0f / W, ry = rpx * 2.0f / H;
        if (cx < -1.0f - rx * 3.0f || cx > 1.0f + rx * 3.0f) continue;

        const float* sig = b.look.sig;
        if (occluders) {
            if (b.isSun) continue;
            r.fill(0.0f, 0.0f, 0.0f, strength);
            r.ellipse(cx, cy, rx, ry, 36);
            continue;
        }
        if (b.isSun) {
            // Seen through more and more air as it sinks, the sun reddens and
            // its glow spreads: the same extinction that grades the light on
            // the ground. (No change on an airless world.)
            float sunS = up.dot(toSunHere);
            float low = here.atmosphere ? 1.0f - smoothstepf(0.0f, 0.40f, sunS) : 0.0f;
            LightParams LP = lightParams(here);
            float excess = std::fmax(1.0f / std::fmax(sunS * 0.9f + 0.1f, 0.05f) - 2.0f, 0.0f);
            float tint[3];
            for (int k = 0; k < 3; k++) tint[k] = expf(-LP.extK[k] * excess * 0.8f);
            // One smooth glow: a gradient fan from the disc out to nothing
            // (stacked translucent discs would read as concentric rings).
            r.setBlend(Renderer2D::Blend::Additive);
            const int segs = 40;
            const float glowK = 3.4f + 5.0f * low;       // glow radius, in core radii
            Renderer2D::Color hot{sig[0] * tint[0], sig[1] * tint[1], sig[2] * tint[2],
                                  (0.60f + 0.15f * low) * strength};
            Renderer2D::Color none{hot.r, hot.g, hot.b, 0.0f};
            Vec2 c(cx, cy);
            for (int k = 0; k < segs; k++) {
                float a0 = (float)k / segs * 6.2831853f, a1 = (float)(k + 1) / segs * 6.2831853f;
                Vec2 e0(cx + cosf(a0) * rx * glowK, cy + sinf(a0) * ry * glowK);
                Vec2 e1(cx + cosf(a1) * rx * glowK, cy + sinf(a1) * ry * glowK);
                r.triangleV(c, hot, e0, none, e1, none);
            }
            r.setBlend(Renderer2D::Blend::Normal);
            r.fill((sig[0] * 0.25f + 0.75f) * (0.35f + 0.65f * tint[0]),
                   (sig[1] * 0.25f + 0.75f) * (0.35f + 0.65f * tint[1]),
                   (sig[2] * 0.25f + 0.75f) * (0.35f + 0.65f * tint[2]), strength);
            r.ellipse(cx, cy, rx, ry, 36);
            continue;
        }

        // Phase. cosPhase = +1: the lit hemisphere faces us (full); -1: we are
        // looking at the night side (new — nothing to draw).
        Vec2 bodyToSun = (sunW - b.center).normalize();
        Vec2 bodyToUs = (focus - b.center).normalize();
        float cosPhase = bodyToSun.dot(bodyToUs);
        if (cosPhase < -0.985f) continue;
        // Bright limb toward the star's place on the dome (px, +y down).
        Vec2 limb(sunDome.x - dp.x, sunDome.y - dp.y);
        float ll = limb.length();
        limb = ll > 1.0f ? limb * (1.0f / ll) : Vec2(1.0f, 0.0f);
        Vec2 across(-limb.y, limb.x);

        // The lit region of a sphere, seen in projection: for every height
        // across the disc it runs from the terminator (a half-ellipse whose
        // width is cosPhase) out to the bright limb. Emitted as strips.
        float a = strength * (1.0f - 0.45f * day);
        r.fill(sig[0], sig[1], sig[2], a);
        auto toClip = [&](float alongPx, float acrossPx) {
            float ox = limb.x * alongPx + across.x * acrossPx;
            float oy = limb.y * alongPx + across.y * acrossPx;
            return Vec2(cx + ox * 2.0f / W, cy - oy * 2.0f / H);
        };
        const int segs = 24;
        for (int k = 0; k < segs; k++) {
            float s0 = -90.0f + 180.0f * (float)k / segs;
            float s1 = -90.0f + 180.0f * (float)(k + 1) / segs;
            float c0 = cosd(s0), c1 = cosd(s1), y0 = sind(s0) * rpx, y1 = sind(s1) * rpx;
            Vec2 o0 = toClip(rpx * c0, y0), o1 = toClip(rpx * c1, y1);                     // limb
            Vec2 t0 = toClip(-rpx * cosPhase * c0, y0), t1 = toClip(-rpx * cosPhase * c1, y1);  // terminator
            r.quad(o0.x, o0.y, o1.x, o1.y, t1.x, t1.y, t0.x, t0.y);
        }
    }
    r.endScreenSpace();
    r.end();
}

// A far, hazy cloud band high in the sky behind the ridges — a soft undulating
// ribbon at the top of the atmosphere that adds a whole plane between the flat
// sky and the farthest hills. Anchored to world angle (so flying reveals new
// puffs) but pinned overhead in radius (far things barely shift). Terminator-
// shaded and faded out toward space like the rest of the surface dressing.
static void drawFarClouds(const Mat3& viewMat, float time) {
    const Planet& p = dominantPlanet();
    if (p.isSun || !p.atmosphere || p.look.cloudCover <= 0.0f) return;
    float strength = surfaceDressing() * (p.look.cloudCover < 1.0f ? p.look.cloudCover : 1.0f);
    if (strength <= 0.01f) return;

    Vec2 focus = playerPos();
    Vec2 toSun = (sunWorldPos() - p.center).normalize();
    float viewAngle = atan2d(focus.y - p.center.y, focus.x - p.center.x);
    float thickness = p.atmosphereOuterRadius() - p.baseRadius;
    if (thickness < 1.0f) return;
    float R0 = p.baseRadius + thickness * 0.62f;   // inner edge (alpha 0)
    float Rm = p.baseRadius + thickness * 0.78f;   // bright middle
    float R1 = p.baseRadius + thickness * 0.95f;   // outer edge (alpha 0)
    const float span = 46.0f;                      // degrees each side of view
    const int seg = 96;

    auto puff = [&](float ang) {
        float n = 0.5f + 0.5f * sinf(ang * 0.05f + time * 0.02f)
                + 0.32f * sinf(ang * 0.13f - time * 0.015f);
        n = n < 0 ? 0 : n;
        return powf(n * 0.62f, 1.6f);              // sparse, soft gaps
    };
    // Lit like the main cloud layer: the graded day/dusk light, a little
    // ahead of the ground because the band stands high.
    LightParams LP = lightParams(p);
    auto lightAt = [&](float ang, float out[3]) {
        groundLight(LP, cosd(ang) * toSun.x + sind(ang) * toSun.y + 0.10f, out);
    };

    Renderer2D& r = app.renderer;
    r.begin(viewMat, app.width, app.height);
    for (int i = 0; i < seg; i++) {
        float a1 = viewAngle - span + 2.0f * span * ((float)i / seg);
        float a2 = viewAngle - span + 2.0f * span * ((float)(i + 1) / seg);
        float l1[3], l2[3];
        lightAt(a1, l1);
        lightAt(a2, l2);
        float p1 = puff(a1) * strength;
        float p2 = puff(a2) * strength;
        auto col = [&](float pa, const float l[3]) {
            // pale cloud in this world's cloud color, in that light
            return Renderer2D::Color{p.look.cloudLit[0] * 0.86f * l[0], p.look.cloudLit[1] * 0.88f * l[1],
                                     p.look.cloudLit[2] * 0.96f * l[2], pa * 0.55f};
        };
        Renderer2D::Color c1 = col(p1, l1), c2 = col(p2, l2);
        Renderer2D::Color clr1{c1.r, c1.g, c1.b, 0.0f}, clr2{c2.r, c2.g, c2.b, 0.0f};
        Vec2 i1(p.center.x + cosd(a1) * R0, p.center.y + sind(a1) * R0);
        Vec2 i2(p.center.x + cosd(a2) * R0, p.center.y + sind(a2) * R0);
        Vec2 m1(p.center.x + cosd(a1) * Rm, p.center.y + sind(a1) * Rm);
        Vec2 m2(p.center.x + cosd(a2) * Rm, p.center.y + sind(a2) * Rm);
        Vec2 o1(p.center.x + cosd(a1) * R1, p.center.y + sind(a1) * R1);
        Vec2 o2(p.center.x + cosd(a2) * R1, p.center.y + sind(a2) * R1);
        // inner edge -> middle
        r.triangleV(i1, clr1, m1, c1, m2, c2);
        r.triangleV(i1, clr1, m2, c2, i2, clr2);
        // middle -> outer edge
        r.triangleV(m1, c1, o1, clr1, o2, clr2);
        r.triangleV(m1, c1, o2, clr2, m2, c2);
    }
    r.end();
}

// Volumetric light shafts (god rays): soft additive beams raking through the
// atmosphere parallel to the sun direction. Center-bright, edge-transparent,
// tapering from the sky down toward the ground, drifting slowly. Only on the
// lit side (sun above the local horizon), brightest at grazing "golden-hour"
// sun angles, and faded out on the climb to space. Drawn in the sky before the
// body so the terrain occludes their lower ends, like real shafts hitting ground.
static void drawLightShafts(const Mat3& viewMat, float time) {
    const Planet& p = dominantPlanet();
    if (p.isSun || !p.atmosphere) return;                // shafts need air to scatter in
    float strength = surfaceDressing();
    if (strength <= 0.01f) return;

    Vec2 focus = playerPos();
    Vec2 toSun = (sunWorldPos() - p.center).normalize();
    float viewAngle = atan2d(focus.y - p.center.y, focus.x - p.center.x);
    Vec2 up(cosd(viewAngle), sind(viewAngle));
    float dayMask = up.x * toSun.x + up.y * toSun.y;    // sun height over horizon
    if (dayMask <= 0.02f) return;                        // sun down: no shafts
    float grazeBoost = 0.55f + 0.45f * (1.0f - dayMask); // stronger at low sun
    float vis = strength * dayMask * grazeBoost;

    Vec2 d(-toSun.x, -toSun.y);          // ray travel: away from the sun
    Vec2 perp(-d.y, d.x);
    float thickness = p.atmosphereOuterRadius() - p.baseRadius;
    if (thickness < 1.0f) return;
    float len = thickness * 2.6f;
    float worldPerPx = 1.0f / app.view.scale;
    float halfW = app.width * worldPerPx * 0.7f;

    // Brightness along a beam follows the air it passes through: nothing above
    // the atmosphere (a beam is only visible where there is air to scatter
    // it — without this the upper ends showed as streaks against space once
    // the camera pulled back), strongest in the middle of the shell, dimmer
    // again toward the ground.
    auto airGlow = [&](Vec2 pt) {
        float h = (dist(pt.x, pt.y, p.center.x, p.center.y) - p.baseRadius) / thickness;
        return (1.0f - smoothstepf(0.50f, 0.92f, h)) * (0.18f + 0.82f * smoothstepf(-0.05f, 0.45f, h));
    };

    Renderer2D& r = app.renderer;
    r.begin(viewMat, app.width, app.height);
    r.setBlend(Renderer2D::Blend::Additive);
    const int N = 9;
    const int SEG = 6;
    for (int i = 0; i < N; i++) {
        float f = (float)i / (N - 1) - 0.5f;             // -0.5..0.5 across view
        float drift = sinf(time * 0.05f + i * 1.7f) * halfW * 0.09f;
        float off = f * (2.0f * halfW) + drift;
        Vec2 c(focus.x + perp.x * off, focus.y + perp.y * off);
        float w = thickness * 0.10f * (0.55f + 0.5f * sinf(time * 0.07f + i * 2.3f));
        if (w < thickness * 0.03f) w = thickness * 0.03f;
        float baseA = 0.06f * vis * (0.7f + 0.3f * sinf(time * 0.09f + i));
        Vec2 prev(c.x - d.x * len * 0.5f, c.y - d.y * len * 0.5f);   // sky end
        float prevA = baseA * airGlow(prev);
        for (int k = 1; k <= SEG; k++) {
            float t = (float)k / SEG - 0.5f;
            Vec2 cur(c.x + d.x * len * t, c.y + d.y * len * t);
            float curA = baseA * airGlow(cur);
            if (prevA > 0.0005f || curA > 0.0005f) {
                Renderer2D::Color c0{1.0f, 0.93f, 0.74f, prevA}, c1{1.0f, 0.93f, 0.74f, curA};
                Renderer2D::Color edge{1.0f, 0.93f, 0.74f, 0.0f};
                Vec2 p0m(prev.x - perp.x * w, prev.y - perp.y * w), p0p(prev.x + perp.x * w, prev.y + perp.y * w);
                Vec2 p1m(cur.x - perp.x * w, cur.y - perp.y * w), p1p(cur.x + perp.x * w, cur.y + perp.y * w);
                r.triangleV(p0m, edge, prev, c0, cur, c1);       // left half
                r.triangleV(p0m, edge, cur, c1, p1m, edge);
                r.triangleV(prev, c0, p0p, edge, p1p, edge);     // right half
                r.triangleV(prev, c0, p1p, edge, cur, c1);
            }
            prev = cur;
            prevA = curA;
        }
    }
    r.setBlend(Renderer2D::Blend::Normal);
    r.end();
}

// The distant haze layers of the world you're at, drawn behind the body so the
// terrain occludes everything below the horizon (painter's order).
//
// The layers are translucent on purpose: letting the sky show through is how a
// range gets its haze and reads as far away. But a mountain is solid, so the
// translucency must only ever reveal SKY — never a star, a planet, or the
// outline of another range behind it. Three things enforce that:
//   - starMask = true draws the silhouettes in opaque black right after the
//     starfield and BEFORE the sky. The backdrop there is black space, so this
//     erases exactly the stars (and the distant star's disc) behind the
//     mountains and changes nothing else.
//   - the color pass draws the layers nearest-first with a stencil test, so
//     each pixel is owned by the nearest range that covers it and blends with
//     the sky alone: one flat, hazed color per range, no farther range showing
//     through a nearer one.
//   - that same stencil marks "mountain here" for everything drawn behind the
//     ranges afterwards (see beginBehindRidges).
// How much the close-up backdrop (drawBackdrop) is showing: all of it at the
// walking zoom, none once the camera has pulled back. The world-scale ranges
// below give way to it as it comes in.
static float backdropFade() {
    const Planet& p = dominantPlanet();
    if (p.isSun || !p.atmosphere) return 0.0f;
    float zoomK = app.view.scale / (gDebug.cameraGroundZoom > 1e-4f ? gDebug.cameraGroundZoom : 1e-4f);
    return smoothstepf(0.36f, 0.50f, zoomK) * surfaceDressing();
}

static void drawRidges(const Mat3& viewMat, bool starMask = false) {
    Renderer2D& r = app.renderer;
    const Planet& p = dominantPlanet();
    if (p.ridges.empty()) return;
    Vec2 focus = playerPos();
    Vec2 sunW = sunWorldPos();
    // Ridges are a surface-view dressing: fade them out on the climb to space
    // along with the face fill, so the limb doesn't grow a colored fringe.
    // Close up they give way to the backdrop's screen-sized ranges: at the
    // walking zoom these are thousands of units across, one flat slope.
    float strength = surfaceDressing() * (1.0f - backdropFade());
    if (strength <= 0.01f) return;

    // The pale haze the layers dissolve into (per world; the home's is a warm
    // cream-blue, not pure blue) — the Summer Afternoon trick: distance reads
    // as light, not grey.
    const float hazeR = p.look.haze[0], hazeG = p.look.haze[1], hazeB = p.look.haze[2];

    r.begin(viewMat, app.width, app.height);
    float viewAngle = atan2d(focus.y - p.center.y, focus.x - p.center.x);
    Vec2 toSun = (sunW - p.center).normalize();
    LightParams LP = lightParams(p);
    // p.ridges is stored far-to-near; walk it backwards so the nearest layer
    // is emitted (and claims its pixels) first.
    for (int li = (int)p.ridges.size() - 1; li >= 0; li--) {
        const auto& layer = p.ridges[li];
        // Layer tint faded toward the sky haze by distance (skyMix).
        float cr = layer.tintR + (hazeR - layer.tintR) * layer.skyMix;
        float cg = layer.tintG + (hazeG - layer.tintG) * layer.skyMix;
        float cb = layer.tintB + (hazeB - layer.tintB) * layer.skyMix;
        float shift = viewAngle * layer.follow;

        // ONE flat color per layer (see docs/art-style.md): the layer tint
        // hazed by distance, darkened across the terminator, and hue-
        // shifted to ember inside the dusk band. No gradients, no rim.
        auto colorAt = [&](float angle) {
            // Mask pass: black, fading with the dressing so the stars come
            // back as the ridges fade out on the climb to space.
            if (starMask) return Renderer2D::Color{0.0f, 0.0f, 0.0f, strength};
            // The layer's flat tint in the graded day/dusk/night light — the
            // warm and rose phases of the terminator come from the light.
            float l[3];
            groundLightAt(p, LP, toSun, angle, l);
            return Renderer2D::Color{cr * l[0], cg * l[1], cb * l[2], layer.alpha * strength};
        };

        // Full unclipped bands: crest line down to a fixed skirt radius
        // well below any terrain. The body pass paints the rock over the
        // lower parts (painter's-order occlusion), so the visible color
        // field is continuous everywhere — no terrain reference, no seams,
        // and nothing shifts when the player (and the parallax) moves.
        // Only the stretch around the view is emitted.
        float skirtR = p.baseRadius * 0.85f;
        for (size_t i = 0; i + 1 < layer.points.size(); i++) {
            float a1 = layer.points[i].angle + shift;
            float a2 = layer.points[i + 1].angle + shift;
            float da = std::fmod(a1 - viewAngle + 540.0f, 360.0f) - 180.0f;
            if (fabsf(da) > 50.0f) continue;
            float rt1 = layer.points[i].r + layer.lift;
            float rt2 = layer.points[i + 1].r + layer.lift;
            Vec2 t1(p.center.x + cosd(a1) * rt1, p.center.y + sind(a1) * rt1);
            Vec2 t2(p.center.x + cosd(a2) * rt2, p.center.y + sind(a2) * rt2);
            Vec2 b1(p.center.x + cosd(a1) * skirtR, p.center.y + sind(a1) * skirtR);
            Vec2 b2(p.center.x + cosd(a2) * skirtR, p.center.y + sind(a2) * skirtR);
            Renderer2D::Color c1 = colorAt(a1);
            Renderer2D::Color c2 = colorAt(a2);
            r.triangleV(b1, c1, t1, c1, t2, c2);
            r.triangleV(b1, c1, t2, c2, b2, c2);
        }
    }
    if (starMask) {
        r.end();
        return;
    }
    // Color pass: draw only where no nearer layer has drawn yet, and mark the
    // pixel. Triangles within the one batch are rasterized in order, so the
    // nearest-first emission above is what makes "nearest wins" hold.
    glEnable(GL_STENCIL_TEST);
    glStencilMask(0xFF);
    glStencilFunc(GL_EQUAL, 0, 0xFF);
    glStencilOp(GL_KEEP, GL_KEEP, GL_INCR);
    r.end();
    glDisable(GL_STENCIL_TEST);
}

static float hash01(unsigned int n) {
    n = (n ^ 61u) ^ (n >> 16);
    n *= 9u;
    n ^= n >> 4;
    n *= 0x27d4eb2du;
    n ^= n >> 15;
    return (n & 0xffffffu) * (1.0f / 16777216.0f);
}

// The near plane down in a cave: rock instead of the surface's hills and
// fronds. Jagged rock with stalagmites along the bottom of the frame, a
// ceiling with stalactites along the top, and now and then a drop falling off
// one. Near black whatever the hour (the sun does not reach it), with a faint
// lighter rim so it reads against the dark behind. Screen-anchored like the
// surface band and scrolled the same way; `rise` 0..1 brings it in as you go
// down. Inside drawForeground's screen-space batch.
static void drawCaveFront(Renderer2D& r, const Planet& p, float W, float H, float S, float grow,
                          float rise, float time) {
    struct Layer { float depth, base, amp, feature, tone, spacing; bool top; unsigned int salt; };
    const Layer layers[3] = {
        {2.0f, 0.030f, 0.085f, 700.0f, 0.80f, 150.0f, true,  43u},   // the ceiling
        {1.6f, 0.050f, 0.120f, 900.0f, 1.00f, 210.0f, false, 53u},   // farther floor rock
        {2.4f, 0.010f, 0.100f, 650.0f, 0.55f, 170.0f, false, 61u},   // nearest: darkest, fastest
    };
    // The world's own near tone, nearly put out.
    float base[3];
    for (int k = 0; k < 3; k++) base[k] = 0.018f + p.look.fgTint[k] * 0.10f;
    float zoomRef = 0.2f / (gDebug.cameraGroundZoom > 1e-4f ? gDebug.cameraGroundZoom : 1e-4f);
    for (const Layer& L : layers) {
        float planePerPx = 1.0f / (app.view.scale * L.depth);
        float feature = L.feature * zoomRef, spacingW = L.spacing * zoomRef;
        float F = p.baseRadius / feature;
        float ox = (float)(p.seed % 89u) + L.salt * 5.1f;
        float drop = (1.0f - rise) * 0.45f;              // still coming in
        // Height of the rock (fraction of the screen) at a screen x from the
        // center: ridged noise, so the edge is broken rock, not rolling hills.
        auto heightAt = [&](float xpx) {
            float a = (S + xpx * planePerPx) / p.baseRadius;
            float n1 = app.fgNoise.noise(cosf(a) * F + ox, sinf(a) * F);
            float n2 = app.fgNoise.noise(cosf(a) * F * 3.1f - ox, sinf(a) * F * 3.1f + 17.0f);
            float ridge = 1.0f - fabsf(n1);
            float v = smoothstepf(0.25f, 1.0f, ridge) * 0.8f + (0.5f + 0.5f * n2) * 0.2f;
            return (L.base + L.amp * v) * grow - drop;
        };
        // Screen y in clip space of a height (from the bottom, or the top).
        auto clipY = [&](float h) { return L.top ? 1.0f - 2.0f * h : -1.0f + 2.0f * h; };
        float edge = L.top ? 1.0f : -1.0f;
        const int N = 96;
        for (int pass = 0; pass < 2; pass++) {
            // Pass 0 the rim (a couple of px proud of the rock), pass 1 the rock.
            float lift = pass == 0 ? 2.0f / H : 0.0f;
            float tone = pass == 0 ? L.tone * 2.4f : L.tone;
            r.fill(base[0] * tone, base[1] * tone, base[2] * tone, 1.0f);
            float hPrev = heightAt(-W * 0.5f);
            for (int i = 0; i < N; i++) {
                float x0 = -1.0f + 2.0f * (float)i / N, x1 = -1.0f + 2.0f * (float)(i + 1) / N;
                float hNext = heightAt(x1 * W * 0.5f);
                if (hPrev > 0.0f || hNext > 0.0f) {
                    float y0 = clipY((hPrev > 0 ? hPrev : 0.0f) + lift);
                    float y1 = clipY((hNext > 0 ? hNext : 0.0f) + lift);
                    r.quad(x0, edge, x1, edge, x1, y1, x0, y0);
                }
                hPrev = hNext;
            }
        }
        // Spikes: stalactites hanging off the ceiling, stalagmites standing
        // on the floor rock. Some stalactites drip.
        int perRev = (int)(6.2831853f * p.baseRadius / spacingW);
        if (perRev < 8) perRev = 8;
        float spacing = 6.2831853f * p.baseRadius / perRev;
        float halfSpan = (W * 0.5f + 80.0f) * planePerPx;
        int k0 = (int)floorf((S - halfSpan) / spacing), k1 = (int)ceilf((S + halfSpan) / spacing);
        if (k1 - k0 > 90) continue;
        for (int k = k0; k <= k1; k++) {
            unsigned int idx = (unsigned int)(((k % perRev) + perRev) % perRev);
            unsigned int h = idx * 6151u + L.salt * 92821u + p.seed * 37u;
            if (hash01(h) > (L.top ? 0.62f : 0.40f)) continue;
            float c = ((float)k + (hash01(h + 1u) - 0.5f) * 0.7f) * spacing;
            float xpx = (c - S) / planePerPx;
            float hf = heightAt(xpx);
            if (hf <= 0.004f) continue;
            float len = H * (0.035f + 0.075f * hash01(h + 2u) * hash01(h + 5u)) * grow * (L.depth / 2.4f + 0.3f) * (L.top ? 1.35f : 1.0f);
            float half = len * (0.10f + 0.06f * hash01(h + 3u));
            float lean = (hash01(h + 4u) - 0.5f) * 0.25f * len;
            float bx = xpx * 2.0f / W;
            float by = clipY(hf - 0.004f);
            float dir = L.top ? -1.0f : 1.0f;            // clip y the spike points along
            float tipX = (xpx + lean) * 2.0f / W, tipY = by + dir * len * 2.0f / H;
            r.fill(base[0] * L.tone, base[1] * L.tone, base[2] * L.tone, 1.0f);
            r.triangle(bx - half * 2.0f / W, by, tipX, tipY, bx + half * 2.0f / W, by);
            // A shorter one leaning off its side, so they come in clumps.
            if (hash01(h + 6u) < 0.5f) {
                float s = 0.45f + 0.2f * hash01(h + 7u);
                float off = (hash01(h + 8u) < 0.5f ? -1.0f : 1.0f) * half * 1.3f;
                r.triangle((xpx + off - half * 0.7f) * 2.0f / W, by,
                           (xpx + off + lean * 0.5f) * 2.0f / W, by + dir * len * s * 2.0f / H,
                           (xpx + off + half * 0.7f) * 2.0f / W, by);
            }
            // A drop: gathers at the tip, falls a little way and goes.
            if (L.top && hash01(h + 9u) < 0.3f && rise > 0.9f) {
                float period = 2.6f + 3.5f * hash01(h + 10u);
                float t = fmodf(time / 3.0f + hash01(h + 11u) * period, period);   // seconds (time runs x3)
                float fall = t - 0.9f;                       // the first 0.9 s it gathers
                float dropPx = fall > 0.0f ? 0.5f * 900.0f * fall * fall : 0.0f;
                float fade = fall > 0.0f ? 1.0f - smoothstepf(0.25f, 0.55f, fall) : smoothstepf(0.0f, 0.9f, t);
                if (fade > 0.01f) {
                    float dx = (xpx + lean) * 2.0f / W;
                    float dy = tipY - dropPx * 2.0f / H;
                    float rr = (fall > 0.0f ? 1.6f : 1.0f + 0.8f * fade);
                    r.fill(0.42f, 0.50f, 0.56f, 0.55f * fade);
                    r.quad(dx - rr * 2.0f / W, dy, dx, dy + rr * 2.6f / H,
                           dx + rr * 2.0f / W, dy, dx, dy - rr * 2.6f / H);
                }
            }
        }
    }
}

// The close-up backdrop: mountain ranges with peaks, and on a grassed world
// rows of pine treeline in front of them, BEHIND the ground (the body pass
// paints the land over their feet). The user's reference picture,
// 2026-12-08: blue ranges going pale with distance over rows of forest. The
// world's own ranges (drawRidges) are sized for the zoomed-out view, peaks
// thousands of units apart, so at the walking zoom they showed as one flat
// slope filling the sky; these are sized to the screen instead.
//
// Screen-anchored like the near band (drawForeground) and built the same
// way: each layer a silhouette sampled on a circle round the world (so it
// wraps), scrolled by your travel along the surface times the layer's depth
// factor (farther = slower), and sinking by the same share of what the ground
// sinks as you climb. (Until 2026-12-08 they sank by 0.15 + 4x that share, so
// the near trees dropped almost as far as the ground on a jump while they
// slid a fifth as far sideways: the user, "The paralax trees seem to be moving
// too much when I jump up. I feel like that math might be off a bit".)
// Each is one flat colour, its tint hazed toward the sky by distance and in
// the hour's light (rules 4 and 4a of docs/art-style.md). Drawn opaque, after
// the things that live behind the mountains, so it hides them as a range
// does. Fades in at the walking zoom as the world's ranges fade out.
static void drawBackdrop() {
    float fade = backdropFade();
    if (fade <= 0.01f) return;
    const Planet& p = dominantPlanet();
    float W = (float)app.width, H = (float)app.height;
    Vec2 focus(app.view.focusX, app.view.focusY);
    float theta = atan2f(focus.y - p.center.y, focus.x - p.center.x);
    float R = p.baseRadius;
    float sinkBase = app.camAlt * app.view.scale / H;           // how far the ground has dropped, screen heights
    float ground = 0.5f - gDebug.cameraHorizon;                 // the ground line, screen heights up from the bottom

    Vec2 up(cosf(theta), sinf(theta));
    Vec2 toSun = (sunWorldPos() - p.center).normalize();
    float light[3];
    groundLight(lightParams(p), up.dot(toSun), light);
    {
        float keep = 1.0f - 0.92f * nightStrength() * nightAt(focus);   // dark nights: the land goes black
        for (float& c : light) c *= keep;
    }
    const PlanetLook& L = p.look;
    // Sizes below are for the walking zoom; zoomed out they shrink with the
    // world, so the ranges don't loom over a valley that has got smaller.
    // (Only their heights: where things are round the world is worked out at
    // the walking zoom, so zooming spreads them out or draws them in about
    // the middle and nothing else. With the spacing taken at the capped size,
    // past 1.5x the count of trees round the world changed with every step of
    // the wheel and they all moved: the user, "When I zoom in and out the
    // trees are flying to the left and right".)
    const float groundZoom = gDebug.cameraGroundZoom > 1e-4f ? gDebug.cameraGroundZoom : 1e-4f;
    float zk = app.view.scale / groundZoom;
    if (zk > 1.5f) zk = 1.5f;
    bool forest = L.underDirt > 0.0f && L.floraDensity > 0.0f;          // pine rows only on a grassed world

    // depth: the share of your travel the layer scrolls by (and of your climb
    // it sinks by); base/amp: its foot and peaks above the ground line, screen
    // heights; feature: px between peaks at this size of window; tint: 0 the
    // far range colour .. 1 the near; haze: how far into the sky colour.
    struct Range { float depth, base, amp, featurePx, tint, haze; unsigned int salt; };
    const Range ranges[3] = {
        {0.020f, 0.06f, 0.36f, 620.0f, 0.00f, 0.42f, 71u},
        {0.045f, 0.03f, 0.25f, 430.0f, 0.50f, 0.24f, 83u},
        {0.080f, 0.00f, 0.15f, 300.0f, 1.00f, 0.14f, 97u},
    };
    Renderer2D& r = app.renderer;
    r.begin(Mat3(), app.width, app.height);
    r.beginScreenSpace();
    auto shade = [&](const float* c, float haze) {
        float out[3];
        for (int k = 0; k < 3; k++) out[k] = (c[k] + (L.haze[k] - c[k]) * haze) * light[k];
        return Renderer2D::Color{out[0], out[1], out[2], fade};
    };
    const int N = 120;
    for (const Range& g : ranges) {
        float tint[3];
        for (int k = 0; k < 3; k++) tint[k] = L.ridgeFar[k] + (L.ridgeNear[k] - L.ridgeFar[k]) * g.tint;
        Renderer2D::Color c = shade(tint, g.haze);
        r.fill(c.r, c.g, c.b, c.a);
        float sink = sinkBase * g.depth;                         // (as it scrolls: see below)
        // Noise on a circle of the layer's own size, so it wraps round the world.
        float Rl = R * g.depth * app.view.scale;                 // the layer's circumference / 2pi, px
        float F = R * g.depth * groundZoom / g.featurePx;        // (bumps round the world: the same at any zoom)
        float ox = (float)(p.seed % 61u) + g.salt * 3.7f;
        auto heightAt = [&](float xpx) {
            float a = theta + xpx / Rl;
            float n1 = app.fgNoise.noise(cosf(a) * F + ox, sinf(a) * F + 7.0f);
            float n2 = app.fgNoise.noise(cosf(a) * F * 2.7f - ox, sinf(a) * F * 2.7f + 41.0f);
            float ridge = 1.0f - fabsf(n1);                      // ridged: peaks, not swells
            float v = ridge * ridge * 0.82f + (0.5f + 0.5f * n2) * 0.18f;
            return ground + (g.base + g.amp * v) * zk - sink;
        };
        float hPrev = heightAt(-W * 0.5f);
        for (int i = 0; i < N; i++) {
            float x0 = -1.0f + 2.0f * (float)i / N, x1 = -1.0f + 2.0f * (float)(i + 1) / N;
            float hNext = heightAt(x1 * W * 0.5f);
            r.quad(x0, -1.0f, x1, -1.0f, x1, -1.0f + 2.0f * hNext, x0, -1.0f + 2.0f * hPrev);
            hPrev = hNext;
        }
    }

    if (forest) {
        // Two rows of pines between the ranges and the ground: the far row
        // small and blue with distance, the near one taller and greener.
        struct Row { float depth, base, tall, spacingPx, green, haze; unsigned int salt; };
        const Row rows[2] = {
            {0.12f, 0.010f, 0.075f, 15.0f, 0.45f, 0.34f, 113u},
            {0.20f, -0.004f, 0.115f, 22.0f, 0.75f, 0.14f, 131u},
        };
        for (const Row& w : rows) {
            float col[3];
            for (int k = 0; k < 3; k++) {
                float pine = L.flora[k] * 0.62f;
                col[k] = L.ridgeNear[k] + (pine - L.ridgeNear[k]) * w.green;
            }
            Renderer2D::Color c = shade(col, w.haze);
            r.fill(c.r, c.g, c.b, c.a);
            float sink = sinkBase * w.depth;
            float foot = ground + w.base * zk - sink;
            // A strip under the trees, so the row is solid down to the ground.
            r.quad(-1.0f, -1.0f, 1.0f, -1.0f, 1.0f, -1.0f + 2.0f * (foot + 0.008f), -1.0f, -1.0f + 2.0f * (foot + 0.008f));
            // Trees at fixed spots round the world, scrolled with the row.
            // (Each tree has its angle round the world; the count is
            // fixed by the walking zoom and the window's width.)
            float Rl = R * w.depth * app.view.scale;             // px a radian of the row, now
            float spacing = w.spacingPx * (W / 1400.0f > 0.6f ? W / 1400.0f : 0.6f);
            int perRev = (int)(6.2831853f * R * w.depth * groundZoom / spacing);
            if (perRev < 16) perRev = 16;
            float dA = 6.2831853f / perRev;                      // radians between trees
            float reach = (W * 0.5f + 60.0f) / Rl / dA;          // trees from the middle to an edge
            int k0 = (int)floorf(theta / dA - reach), k1 = (int)ceilf(theta / dA + reach);
            for (int k = k0; k <= k1; k++) {
                unsigned int idx = (unsigned int)(((k % perRev) + perRev) % perRev);
                unsigned int h = idx * 2654435761u + w.salt * 97u + p.seed * 13u;
                if (hash01(h) < 0.12f) continue;                 // the odd gap
                float xpx = ((float)k * dA + (hash01(h + 1u) - 0.5f) * dA * 0.8f - theta) * Rl;
                float tall = H * w.tall * zk * (0.55f + 0.6f * hash01(h + 2u));
                float half = tall * (0.20f + 0.06f * hash01(h + 3u));
                float bx = xpx * 2.0f / W, by = -1.0f + 2.0f * foot;
                float th = tall * 2.0f / H, hw = half * 2.0f / W;
                // Three tiers, each narrower and higher.
                for (int t = 0; t < 3; t++) {
                    float y0 = by + th * (0.10f + 0.27f * t), y1 = by + th * (0.55f + 0.225f * t);
                    float ww = hw * (1.0f - 0.24f * t);
                    r.triangle(bx - ww, y0, bx, y1, bx + ww, y0);
                }
                r.quad(bx - hw * 0.12f, by, bx + hw * 0.12f, by, bx + hw * 0.12f, by + th * 0.12f, bx - hw * 0.12f, by + th * 0.12f);
            }
        }
    }
    r.endScreenSpace();
    r.end();
}

// The near framing planes: two dark silhouette bands along the bottom of the
// frame, closer to the camera than the action — the plane that passes in front
// of everything and shoves the scene behind it into depth.
//
// They are anchored to the SCREEN, not to the planet: the band always occupies
// the bottom edge and can never rise over the player, so nothing needs to be
// cut out of it to keep the ship visible. They still behave like near geometry:
//   - the silhouette is a fixed profile around the planet (noise sampled on a
//     circle, so it wraps), scrolled by the player's travel along the surface
//     times the layer's depth factor — nearer = faster;
//   - climbing makes them drop away faster than the ground does, so they are
//     gone within a few ship-lengths of lift-off;
//   - pulling the camera back shrinks them off the bottom of the frame.
// Spires and fronds stand on each band and sway. Flat color per layer,
// terminator-shaded, tinted from the world's own basin tone.
static void drawForeground(float time) {
    const Planet& p = dominantPlanet();
    if (p.isSun || gDebug.foreground <= 0.001f) return;
    float W = (float)app.width, H = (float)app.height;
    float zoomK = app.view.scale / (gDebug.cameraGroundZoom > 1e-4f ? gDebug.cameraGroundZoom : 1e-4f);
    if (zoomK < 0.25f) return;                     // pulled back: the near plane has left the frame
    if (zoomK > 1.5f) zoomK = 1.5f;
    float grow = smoothstepf(0.25f, 0.6f, zoomK) * zoomK * gDebug.foreground;
    // Never taller than the room under the player: the tallest band plus the
    // tallest prop on it is ~0.36 of the screen at grow = 1, and the player's
    // ground line sits (0.5 - cameraHorizon) above the bottom edge. Without
    // this cap, zooming in grew the band (and its fronds) up over the ship.
    float maxGrow = (0.5f - gDebug.cameraHorizon) / 0.36f;
    if (grow > maxGrow) grow = maxGrow;

    Vec2 focus(app.view.focusX, app.view.focusY);  // the camera point: already smoothed
    float theta = atan2f(focus.y - p.center.y, focus.x - p.center.x);
    float S = theta * p.baseRadius;                // travel along the surface
    // Down a hole the surface's hills and fronds are not in front of you:
    // they sink out of the frame, and the cave's own near rock comes up in
    // their place (drawCaveFront, below).
    float caveK = app.spacewalking ? smoothstepf(0.15f, 0.85f, app.inHole) : 0.0f;
    float sinkBase = app.camAlt * app.view.scale / H + caveK * 0.6f;   // how far the ground has dropped, screen heights

    Vec2 up(cosf(theta), sinf(theta));
    Vec2 toSun = (sunWorldPos() - p.center).normalize();
    float light[3];
    groundLight(lightParams(p), up.dot(toSun), light);
    // By night the land behind is black (see "Dark nights"): so are these,
    // the nearest of it.
    {
        float keep = 1.0f - 0.92f * nightStrength() * nightAt(focus);
        for (float& c : light) c *= keep;
    }

    struct Layer { float depth, base, amp, feature, tone, propSpacing; unsigned int salt; };
    const Layer layers[2] = {
        {1.5f, 0.070f, 0.170f, 1500.0f, 1.00f, 760.0f, 11u},   // mid-dark plane
        {2.3f, 0.015f, 0.130f, 1100.0f, 0.55f, 520.0f, 29u},   // nearest: darkest, fastest
    };

    Renderer2D& r = app.renderer;
    r.begin(Mat3(), app.width, app.height);
    r.beginScreenSpace();
    for (const Layer& L : layers) {
        float sink = sinkBase * L.depth * 1.25f;
        float planePerPx = 1.0f / (app.view.scale * L.depth);   // plane units per screen px
        // The lump and prop spacings in the table are world units at a ground
        // zoom of 0.2. Rescale them to the actual ground zoom, so the band
        // shows the same number of hills and props across the screen whatever
        // that is set to (at a close zoom they would otherwise stretch into
        // one flat slope with a prop every few screens).
        float zoomRef = 0.2f / (gDebug.cameraGroundZoom > 1e-4f ? gDebug.cameraGroundZoom : 1e-4f);
        float feature = L.feature * zoomRef, propSpacing = L.propSpacing * zoomRef;
        float F = p.baseRadius / feature;                        // noise-circle radius
        float ox = (float)(p.seed % 97u) + L.salt * 7.3f;
        // Band height (fraction of screen height) at a screen x in px from center.
        auto heightAt = [&](float xpx) {
            float a = (S + xpx * planePerPx) / p.baseRadius;     // angle around the planet
            float n = app.fgNoise.noise(cosf(a) * F + ox, sinf(a) * F) * 0.75f +
                      app.fgNoise.noise(cosf(a) * F * 2.3f - ox, sinf(a) * F * 2.3f + 31.0f) * 0.25f;
            float v = smoothstepf(0.18f, 0.82f, 0.5f + 0.5f * n);
            return (L.base + L.amp * v) * grow - sink;
        };

        r.fill(p.look.fgTint[0] * L.tone * light[0], p.look.fgTint[1] * L.tone * light[1],
               p.look.fgTint[2] * L.tone * light[2], 1.0f);
        const int N = 80;
        float hPrev = heightAt(-W * 0.5f);
        for (int i = 0; i < N; i++) {
            float x0 = -1.0f + 2.0f * (float)i / N, x1 = -1.0f + 2.0f * (float)(i + 1) / N;
            float hNext = heightAt(x1 * W * 0.5f);
            if (hPrev > 0.0f || hNext > 0.0f) {
                float y0 = -1.0f + 2.0f * (hPrev > 0 ? hPrev : 0.0f);
                float y1 = -1.0f + 2.0f * (hNext > 0 ? hNext : 0.0f);
                r.quad(x0, -1.0f, x1, -1.0f, x1, y1, x0, y0);
            }
            hPrev = hNext;
        }

        // Props standing on the band, at fixed spots around the planet.
        if (p.look.propDensity <= 0.0f) continue;
        int perRev = (int)(6.2831853f * p.baseRadius / propSpacing);
        if (perRev < 8) perRev = 8;
        float spacing = 6.2831853f * p.baseRadius / perRev;
        float halfSpan = (W * 0.5f + 120.0f) * planePerPx;
        int k0 = (int)floorf((S - halfSpan) / spacing), k1 = (int)ceilf((S + halfSpan) / spacing);
        if (k1 - k0 > 60) continue;
        float keep = 0.55f * (p.look.propDensity < 1.5f ? p.look.propDensity : 1.5f);
        for (int k = k0; k <= k1; k++) {
            unsigned int idx = (unsigned int)(((k % perRev) + perRev) % perRev);
            unsigned int h = idx * 7919u + L.salt * 104729u + p.seed * 31u;
            if (hash01(h) > keep) continue;
            float c = ((float)k + (hash01(h + 1u) - 0.5f) * 0.6f) * spacing;
            float xpx = (c - S) / planePerPx;
            float hf = heightAt(xpx);
            if (hf <= 0.004f) continue;
            float size = H * (0.050f + 0.065f * hash01(h + 2u)) * grow * (L.depth / 2.3f + 0.35f);
            bool frond = hash01(h + 3u) < p.look.frondFrac;
            float sway = sinf(time * 0.6f + hash01(h + 4u) * 6.2831853f) * (frond ? 4.0f : 1.2f) * DEG2RAD;
            float baseX = xpx, baseY = (hf - 0.006f) * H;       // px; y up from the bottom edge
            // Triangle in prop-local px (x right, y up), rotated by `rotRad`
            // about the base point, emitted in clip space.
            auto tri = [&](float rotRad, float ax, float ay, float bx, float by, float cx2, float cy2) {
                float cs = cosf(rotRad), sn = sinf(rotRad);
                auto conv = [&](float lx, float ly) {
                    float rx = lx * cs - ly * sn, ry = lx * sn + ly * cs;
                    return Vec2((baseX + rx) * 2.0f / W, -1.0f + (baseY + ry) * 2.0f / H);
                };
                Vec2 A = conv(ax, ay), B = conv(bx, by), C = conv(cx2, cy2);
                r.triangle(A.x, A.y, B.x, B.y, C.x, C.y);
            };
            if (!frond) {
                tri(sway, -0.13f * size, 0, 0, size, 0.13f * size, 0);
                tri(sway, -0.24f * size, 0, -0.07f * size, 0.42f * size, 0.05f * size, 0);
            } else {
                for (int b = -2; b <= 2; b++) {
                    float bl = (1.0f - fabsf((float)b) * 0.16f) * size;
                    tri(sway + (float)b * 15.0f * DEG2RAD, -0.07f * size, 0, 0, bl, 0.07f * size, 0);
                }
            }
        }
    }
    // In a module you are inside walls you built, not in the rock.
    if (caveK > 0.01f && app.inRoom < 0) drawCaveFront(r, p, W, H, S, grow, caveK, time);
    r.endScreenSpace();
    r.end();
}

// Navigation overlay for the zoomed-out view: faint orbit rings, a marker disc
// for every world too small to see at this zoom, and a ring around the one you
// are flying around. Names are DOM labels (shell.html's #nav-labels), placed
// from here each frame. Undiscovered worlds are grey and unnamed.
static void drawNavOverlay(const Mat3& viewMat) {
    float a = app.navAlpha;
    if (a <= 0.02f) {
        if (app.navLabelsShown) {
            EM_ASM({ if (window.setNavLabels) window.setNavLabels(""); });
            app.navLabelsShown = false;
        }
        return;
    }
    Renderer2D& r = app.renderer;
    float px = 1.0f / app.view.scale;
    r.begin(viewMat, app.width, app.height);

    // Orbit rings.
    for (const Planet& b : app.planets) {
        if (b.orbitParent < 0 || b.orbitParent >= (int)app.planets.size()) continue;
        const Planet& par = app.planets[b.orbitParent];
        bool moon = !par.isSun;
        if (moon && b.orbitRadius * app.view.scale < 14.0f) continue;   // too tight to read
        const int segs = 160;
        r.fill(0.62f, 0.74f, 0.92f, (moon ? 0.10f : 0.16f) * a);
        for (int i = 0; i < segs; i++) {
            float a0 = (float)i / segs * 360.0f, a1 = (float)(i + 1) / segs * 360.0f;
            r.line(par.center.x + cosd(a0) * b.orbitRadius, par.center.y + sind(a0) * b.orbitRadius,
                   par.center.x + cosd(a1) * b.orbitRadius, par.center.y + sind(a1) * b.orbitRadius,
                   1.1f * px);
        }
    }

    // Markers + label list.
    app.labelBuf.clear();
    Vec2 ship = app.lander.pos;
    for (int i = 0; i < (int)app.planets.size(); i++) {
        const Planet& b = app.planets[i];
        bool moon = b.orbitParent >= 0 && !app.planets[b.orbitParent].isSun;
        float minR = (b.isSun ? 0.0f : (moon ? 3.0f : 4.5f)) * px;
        float shown = b.baseRadius > minR ? b.baseRadius : minR;
        if (!b.isSun && b.baseRadius < minR) {
            if (b.discovered) r.fill(b.look.sig[0], b.look.sig[1], b.look.sig[2], a);
            else              r.fill(0.50f, 0.52f, 0.56f, a);
            r.circle(b.center.x, b.center.y, minR, 20);
        }
        if (i == app.dominantIdx) {
            float ringR = (b.atmosphereOuterRadius() > shown ? b.atmosphereOuterRadius() : shown) + 5.0f * px;
            const int segs = 40;
            r.fill(0.45f, 1.0f, 0.86f, 0.55f * a);
            for (int k = 0; k < segs; k++) {
                float a0 = (float)k / segs * 360.0f, a1 = (float)(k + 1) / segs * 360.0f;
                r.line(b.center.x + cosd(a0) * ringR, b.center.y + sind(a0) * ringR,
                       b.center.x + cosd(a1) * ringR, b.center.y + sind(a1) * ringR, 1.2f * px);
            }
        }
        // A moon hugging its planet at this zoom would only stack labels.
        if (moon && b.orbitRadius * app.view.scale < 60.0f) continue;
        Vec2 clip = viewMat.transform(b.center);
        float sx = (clip.x * 0.5f + 0.5f) * app.width;
        float sy = (1.0f - (clip.y * 0.5f + 0.5f)) * app.height;
        // Worlds are labelled underneath; the star above (its corona is big,
        // and an inner planet's label would otherwise land on top of it).
        if (b.isSun) sy -= shown * 2.1f * app.view.scale + 34.0f;
        else         sy += shown * app.view.scale + 8.0f;
        if (sx < -40 || sx > app.width + 40 || sy < -20 || sy > app.height + 20) continue;
        float dd = dist(ship.x, ship.y, b.center.x, b.center.y) - b.baseRadius;
        char line[160];
        snprintf(line, sizeof(line), "%d,%d,%s,%s,%d,%d;", (int)sx, (int)sy,
                 b.discovered ? displayName(b).c_str() : "?",
                 b.discovered ? kindLine(b).c_str() : "Uncharted",
                 (int)(dd > 0 ? dd / 1000.0f : 0), i == app.dominantIdx ? 1 : 0);
        app.labelBuf += line;
    }
    r.end();

    EM_ASM({
        if (window.setNavLabels) window.setNavLabels(UTF8ToString($0), $1);
    }, app.labelBuf.c_str(), a);
    app.navLabelsShown = true;
}

// Cinematic depth vignette + near-ground grade: soft black gradient strips down
// the four screen edges, with the BOTTOM darkest so the nearest ground reads as
// closer and richer. Frames the whole scene and pushes the center forward. Pure
// screen space, drawn last over everything.
// The warp, to look at: thin pale streaks across the screen along the way the
// ship is going (against the worlds), longer and faster the harder it runs.
// Flat lines, no glow; they fade with the warp as it winds up and down.
static void drawWarpStreaks(const Mat3& viewMat, float time) {
    float k = (app.warpRate - 1.0f) / 15.0f;                 // 0 .. 1 at full warp
    if (k <= 0.01f || app.state != PLAYING || app.spacewalking) return;
    Vec2 rel = app.lander.vel - warpFrame(app.lander.pos).vel;
    if (rel.length() < 0.5f) return;
    // The way it is going, on screen.
    Vec2 a = viewMat.transform(app.lander.pos), b = viewMat.transform(app.lander.pos + rel.normalize() * 1000.0f);
    Vec2 dir((b.x - a.x) * app.width, (b.y - a.y) * app.height);
    if (dir.length() < 1e-6f) return;
    dir = dir.normalize();
    Vec2 across(-dir.y, dir.x);
    float aspect = (float)app.width / (float)app.height;
    Renderer2D& r = app.renderer;
    r.begin(Mat3(), app.width, app.height);
    r.beginScreenSpace();
    const int N = 46;
    const float span = 1.9f * (aspect > 1.0f ? aspect : 1.0f);      // the box they cross, in screen heights
    for (int i = 0; i < N; i++) {
        float h1 = fmodf(sinf((float)i * 12.9898f) * 43758.5453f, 1.0f), h2 = fmodf(sinf((float)i * 78.233f) * 12543.853f, 1.0f);
        h1 = fabsf(h1); h2 = fabsf(h2);
        float speed = (0.5f + h2) * (0.35f + 2.4f * k);            // screen heights a second, backward
        float u = fmodf(h1 * 7.0f - time * 0.33f * speed, 1.0f);
        if (u < 0.0f) u += 1.0f;
        float along = (u - 0.5f) * span, side = (h2 - 0.5f) * span;
        // (None right over the ship.)
        if (fabsf(side) < 0.07f) continue;
        float len = (0.03f + 0.20f * k) * (0.6f + 0.8f * h1);
        Vec2 c = dir * along + across * side;
        Vec2 p0 = c - dir * (len * 0.5f), p1 = c + dir * (len * 0.5f);
        // Faint at the ends of their run, so none pops in or out.
        float fade = 1.0f - fabsf(u - 0.5f) * 2.0f;
        r.fill(0.82f, 0.92f, 1.0f, (0.10f + 0.30f * k) * (fade < 0.35f ? fade / 0.35f : 1.0f));
        r.line(p0.x / aspect, p0.y, p1.x / aspect, p1.y, 0.0022f + 0.0014f * h2);
    }
    r.endScreenSpace();
    r.end();
}

static void drawVignette() {
    // gDebug.vignette scales the whole effect (1 = the strip alphas below).
    float k = gDebug.vignette;
    if (k <= 0.001f) return;
    Renderer2D& r = app.renderer;
    r.begin(Mat3(), app.width, app.height);   // own batch, or the strips are never flushed
    r.beginScreenSpace();
    auto strip = [&](Vec2 e0, Vec2 e1, Vec2 i1, Vec2 i0, float a) {
        Renderer2D::Color edge{0, 0, 0, a * k}, in{0, 0, 0, 0};
        r.triangleV(e0, edge, e1, edge, i1, in);
        r.triangleV(e0, edge, i1, in, i0, in);
    };
    // bottom (darkest — nearest ground), top, left, right
    strip(Vec2(-1, -1), Vec2(1, -1), Vec2(1, -0.42f), Vec2(-1, -0.42f), 0.46f);
    strip(Vec2(-1, 1),  Vec2(1, 1),  Vec2(1, 0.60f),  Vec2(-1, 0.60f),  0.20f);
    strip(Vec2(-1, -1), Vec2(-1, 1), Vec2(-0.62f, 1), Vec2(-0.62f, -1), 0.24f);
    strip(Vec2(1, -1),  Vec2(1, 1),  Vec2(0.62f, 1),  Vec2(0.62f, -1),  0.24f);
    r.endScreenSpace();
    r.end();
}

// Drifting dust/spore motes at parallax depth planes — the cheap volume cue.
// Each mote's screen position is its base clip pos shifted by the camera's world
// position (scaled by the mote's depth, so near planes slide more) plus a slow
// sway, wrapped to stay on screen. Soft additive specks, faded out toward space.
static void drawMotes(float time) {
    float strength = surfaceDressing() * gDebug.motes;   // off unless the knob is raised
    if (strength <= 0.01f) return;
    // Position relative to the body: the planet itself is travelling along its
    // orbit, and world coordinates would smear the motes across the screen.
    Vec2 focus = playerPos() - dominantPlanet().center;
    // Motes are sunlit dust: they follow the daylight where you stand and are
    // gone at night (where pale specks drifting over the land would read as
    // stars in front of the mountains).
    {
        Vec2 toSun = (sunWorldPos() - dominantPlanet().center).normalize();
        Vec2 up = focus.normalize();
        strength *= smoothstepf(-gDebug.nightSoftness, gDebug.nightSoftness, up.dot(toSun));
        if (strength <= 0.01f) return;
    }
    float aspect = (float)app.width / (float)app.height;
    auto wrap = [](float v) {                 // into [-1,1]
        v = fmodf(v + 1.0f, 2.0f);
        if (v < 0) v += 2.0f;
        return v - 1.0f;
    };
    Renderer2D& r = app.renderer;
    r.beginScreenSpace();
    r.setBlend(Renderer2D::Blend::Additive);
    for (const App::Mote& m : app.motes) {
        float ox = -focus.x * 0.00006f * m.depth + sinf(time * 0.08f + m.phase) * 0.03f;
        float oy = -focus.y * 0.00006f * m.depth + cosf(time * 0.07f + m.phase) * 0.03f;
        float px = wrap(m.x + ox);
        float py = wrap(m.y + oy);
        float a = (0.05f + 0.16f * m.depth) * strength;
        float hx = m.size / aspect, hy = m.size;
        r.fill(0.80f, 0.86f, 0.92f, a);
        r.quad(px - hx, py - hy, px + hx, py - hy, px + hx, py + hy, px - hx, py + hy);
    }
    r.setBlend(Renderer2D::Blend::Normal);
    r.endScreenSpace();
}

static constexpr float SHOOT_TRAIL_LIFE = 0.45f;  // seconds a trail point lingers

// Advance the lone shooting star. Only appears while the player is on foot in an
// atmosphere (a meteor burning up in the air, seen from the ground). A small
// glowing point darts ~50-100px and leaves a short trail that fades behind it.
// Wind you can see. Thin pale strokes in the air near the ground, each
// drawing itself downwind and fading out behind, some curling once round
// into a loop on the way: more of them, and faster, in a gust. Flat lines in
// the horizon's pale colour, in the hour's light; no glow. None where there
// is no air.
static void updateWind(float dt) {
    const Planet& p = dominantPlanet();
    Wind w = worldWind(p);
    float show = surfaceDressing();
    if (w.strength <= 0.0f || show <= 0.05f || app.titleOpen) {
        for (App::WindStroke& s : app.wind) s.alive = false;
        app.windOwed = 0.0f;
        return;
    }
    float perDeg = std::max(1.0f, p.baseRadius) * DEG2RAD;
    for (App::WindStroke& s : app.wind) {
        if (!s.alive) continue;
        s.age += dt;
        s.angle += w.dir * s.speed * dt / perDeg;
        if (s.age >= s.life) s.alive = false;
    }
    float viewAngle = atan2d(app.view.focusY - p.center.y, app.view.focusX - p.center.x);
    float gust = gustAt(p, viewAngle);                       // 0 .. the world's windiness
    app.windOwed += (0.35f + 3.6f * gust) * dt;
    float half = 0.5f * (float)app.width / app.view.scale + 260.0f;      // a little past the screen's edges
    for (; app.windOwed >= 1.0f; app.windOwed -= 1.0f) {
        App::WindStroke* s = nullptr;
        for (App::WindStroke& q : app.wind) if (!q.alive) { s = &q; break; }
        if (!s) break;
        s->alive = true;
        s->age = 0.0f;
        s->life = 1.5f + fxRand() * 1.1f;
        s->len = 150.0f + fxRand() * 210.0f;
        s->angle = viewAngle + (fxRand() * 2.0f - 1.0f) * half / perDeg;
        // Mostly low over the ground, some higher up.
        float up = fxRand();
        s->radius = p.surfaceRadius(s->angle) + 16.0f + up * up * 290.0f;
        bool loops = fxRand() < 0.42f;
        s->loopAt = loops ? s->len * (0.30f + fxRand() * 0.35f) : -1.0f;
        s->loopR = 9.0f + fxRand() * 17.0f;
        s->amp = 3.0f + fxRand() * 9.0f;
        s->ph = fxRand() * 6.2831853f;
        s->speed = 40.0f + 90.0f * gust + fxRand() * 30.0f;
    }
}
static void drawWind(const Mat3& viewMat, float time) {
    const Planet& p = dominantPlanet();
    Wind w = worldWind(p);
    float show = surfaceDressing();
    if (w.strength <= 0.0f || show <= 0.05f) return;
    NearField::Frame f = nearFrame(time);
    // The horizon's pale colour, lighter still, in the hour's light (never
    // quite dark: a faint line still shows at night).
    float lum = std::max(0.30f, std::min(1.0f, (f.light[0] + f.light[1] + f.light[2]) / 3.0f));
    float col[3];
    for (int i = 0; i < 3; i++) col[i] = (p.look.haze[i] + (1.0f - p.look.haze[i]) * 0.65f) * lum;
    float wide = std::max(1.2f, 1.8f * f.px);                 // never under a pixel or two
    Renderer2D& r = app.renderer;
    r.begin(viewMat, app.width, app.height);
    for (const App::WindStroke& s : app.wind) {
        if (!s.alive) continue;
        Vec2 up(cosd(s.angle), sind(s.angle)), fwd = Vec2(-up.y, up.x) * w.dir;
        Vec2 from = p.center + up * s.radius;
        // Its line: straight downwind with a slow rise and fall, and (some)
        // once round a loop part of the way along.
        float loop = s.loopAt >= 0.0f ? 6.2831853f * s.loopR : 0.0f, total = s.len + loop;
        auto at = [&](float d) {
            float x = d, y = 0.0f;
            if (s.loopAt >= 0.0f && d > s.loopAt) {
                if (d < s.loopAt + loop) {
                    float th = (d - s.loopAt) / s.loopR;
                    x = s.loopAt + sinf(th) * s.loopR;
                    y = (1.0f - cosf(th)) * s.loopR;
                } else {
                    x = d - loop;
                }
            }
            y += sinf(x / s.len * 5.2f + s.ph) * s.amp;
            return from + fwd * x + up * y;
        };
        // What shows of it now: a head that runs its length, and a tail fading out behind.
        // (A short tail: a loop should read as a curl being drawn, never as a whole ring.)
        float tail = 0.30f * total, head = s.age / s.life * (total + tail);
        float d0 = std::max(0.0f, head - tail), d1 = std::min(total, head);
        if (d1 - d0 < 4.0f) continue;
        int n = (int)std::min(40.0f, std::max(4.0f, (d1 - d0) / (loop > 0.0f ? 6.0f : 12.0f)));
        float alpha = (0.40f + 0.30f * w.strength) * show;
        Vec2 a = at(d0), an(0, 0);
        float wa = 0.0f;
        for (int i = 1; i <= n; i++) {
            float u = (float)i / (float)n;
            Vec2 b = at(d0 + (d1 - d0) * u);
            Vec2 dir = b - a;
            float L = dir.length();
            if (L < 1e-3f) continue;
            Vec2 nb = Vec2(-dir.y, dir.x) * (1.0f / L);
            // Thin at both ends, and faintest at the tail.
            float wb = wide * sinf(3.14159265f * u) * 0.5f + 0.2f * f.px;
            if (i == 1) an = nb;
            r.fill(col[0], col[1], col[2], alpha * (0.25f + 0.75f * u));
            r.quad(a.x - an.x * wa, a.y - an.y * wa, a.x + an.x * wa, a.y + an.y * wa,
                   b.x + nb.x * wb, b.y + nb.y * wb, b.x - nb.x * wb, b.y - nb.y * wb);
            a = b; an = nb; wa = wb;
        }
    }
    r.end();
}

// ============================================================================
// Rain and snow you can see (the fronts themselves: fallAt, above). Nothing
// is kept from frame to frame. The ground is ruled into lanes a few units
// wide, each lane has a train of drops falling down it one behind the other,
// and where each drop is follows from the clock: so it rains the same in
// every game looking at this place, and wherever the camera goes the rain
// is already there. A lane is far off (small, slow, pale, lost behind the
// ground's edge), or its drops land on the strip of ground the walker
// stands on (NearField's depth): behind the walking line, drawn behind the
// ship and the walker, or in front of it, drawn over them. Rain leaves a
// small splash, or a ring on water; a flake just lands. Both lean with the
// wind, snow far more. Not under the ground, and not in a module that is
// open to the eye.
// ============================================================================
static constexpr float WX_CEIL = 1400.0f;       // it comes into being this far up (out of sight from the ground)
static constexpr float WX_LANE = 6.0f;          // lanes about this wide, along the ground
static constexpr float WX_BACK = -22.0f;        // the furthest behind the walking line a drop lands in sight

static unsigned int wxHash(unsigned int a, unsigned int b) {
    unsigned int h = a * 0x9e3779b1u ^ (b + 0x7f4a7c15u + (a << 6) + (a >> 2));
    h ^= h >> 15; h *= 0x2c1b3c6du;
    h ^= h >> 12; h *= 0x297a2d39u;
    h ^= h >> 15;
    return h;
}

// What the sky is doing where the view is, eased (the overcast and the
// thicker cloud follow these, not the drops).
static void updateWeather(float dt) {
    const Planet& p = dominantPlanet();
    float fall = 0.0f, snow = app.wxSnow;
    if (!app.titleOpen && hasWeather(p)) {
        float a = atan2d(app.view.focusY - p.center.y, app.view.focusX - p.center.x);
        fall = fallAt(p, a);
        snow = snowsAt(p, a) ? 1.0f : 0.0f;
    }
    if (app.wxPlanet != app.dominantIdx) {
        app.wxPlanet = app.dominantIdx;
        app.wxFall = fall;
        app.wxSnow = snow;
        return;
    }
    app.wxFall += (fall - app.wxFall) * std::min(1.0f, dt * 1.2f);
    app.wxSnow += (snow - app.wxSnow) * std::min(1.0f, dt * 0.8f);
}

// One of the two layers: what falls behind the ship and the walker
// (`front` false), or what falls in front of them.
static void drawWeather(const Mat3& viewMat, float time, bool front) {
    if (!front) app.wxDrawn = 0;
    const Planet& p = dominantPlanet();
    float show = surfaceDressing();
    if (app.titleOpen || show <= 0.05f || !hasWeather(p)) return;

    Vec2 focus(app.view.focusX, app.view.focusY);
    Vec2 rel = focus - p.center;
    float viewAngle = atan2d(rel.y, rel.x), viewR = rel.length();
    float perDeg = std::max(1.0f, p.baseRadius) * DEG2RAD;
    float reach = 0.5f * sqrtf((float)app.width * app.width + (float)app.height * app.height) / app.view.scale;
    float rLo = viewR - reach, rHi = viewR + reach;

    // The wind: it slants the rain a little and carries the snow.
    Wind w = worldWind(p);
    float gust = gustAt(p, viewAngle);
    float rainPush = w.dir * (30.0f + 190.0f * gust), snowPush = w.dir * (12.0f + 70.0f * gust);

    // The lanes in sight: those under the view, and downwind of it, whose
    // drops are still crossing it higher up.
    int N = std::max(8, (int)roundf(360.0f * perDeg / WX_LANE));
    float laneDeg = 360.0f / (float)N, laneArc = laneDeg * perDeg;
    bool canSnow = gDebug.weatherKind >= 0.0f ? gDebug.weatherKind > 0.5f : (p.archetype == 2 || p.look.snowCaps);
    float slant = (canSnow ? std::fabs(snowPush) / 58.0f : std::fabs(rainPush) / 560.0f) * 2.0f * reach;   // the most a drop in sight is off its landing place
    float lo = viewAngle - (reach + 40.0f + (w.dir < 0.0f ? slant : 0.0f)) / perDeg;
    float hi = viewAngle + (reach + 40.0f + (w.dir > 0.0f ? slant : 0.0f)) / perDeg;
    int c0 = (int)floorf(lo / laneDeg), c1 = (int)ceilf(hi / laneDeg);

    // How hard it is coming down across that stretch (it changes over
    // thousands of units: three readings, and a straight line between).
    float fallLo = fallAt(p, lo), fallMid = fallAt(p, viewAngle), fallHi = fallAt(p, hi);
    float most = std::max(fallLo, std::max(fallMid, fallHi));
    if (most <= 0.003f) return;

    // Pulled back, there is more world in view and each drop is no smaller
    // on screen: thin them, and never draw more than a screenful can take.
    float zoomK = app.view.scale / (gDebug.cameraGroundZoom > 1e-4f ? gDebug.cameraGroundZoom : 1e-4f);
    float keep = std::min(1.0f, (zoomK / 0.5f) * (zoomK / 0.5f));
    {
        float flakes = app.wxSnow > 0.5f || p.archetype == 2 ? 1.0f : 0.0f;
        float each = 2.0f * reach / (flakes > 0.0f ? 110.0f : 200.0f) * (flakes > 0.0f ? 0.6f : 0.92f);
        float expect = (float)(c1 - c0 + 1) * 0.5f * each * most * keep;
        if (expect > 900.0f) keep *= 900.0f / expect;
    }

    // Their colours: rain is the horizon's pale colour, paler still; snow is
    // the snow on the ground. Both in the hour's light, and never quite dark.
    NearField::Frame nf = nearFrame(time);
    float rainCol[3], snowCol[3];
    for (int k = 0; k < 3; k++) {
        float light = std::max(0.34f, std::min(1.1f, nf.light[k]));
        rainCol[k] = std::min(1.0f, (p.look.haze[k] * 0.40f + 0.60f) * light);
        float white = p.look.snowCaps ? p.look.tones[4][k] : 0.96f;
        snowCol[k] = std::min(1.0f, white * std::max(0.38f, std::min(1.05f, nf.light[k])));
    }
    float px = nf.px;
    float under = 1.0f - app.inHole;                // down a hole, the strip in front of the walker is not shown

    // Modules open to the eye: nothing falls through their insides.
    const Planet::Room* open[8];
    int opens = 0;
    if (front)
        for (const Planet::Room& room : p.rooms)
            if (room.open > 0.02f && opens < 8 && (p.center + room.local - focus).length() < reach + Planet::Room::REACH)
                open[opens++] = &room;

    double t = app.worldFrames / 60.0;
    Renderer2D& r = app.renderer;
    r.begin(viewMat, app.width, app.height);
    int drawn = 0;
    for (int c = c0; c <= c1; c++) {
        unsigned int lh = wxHash((unsigned int)(((c % N) + N) % N), p.seed);
        // Which layer the lane is: far off, just behind the walking line, or in front of it.
        float lz = (float)(lh & 0xffu) / 255.0f;
        bool far = lz < 0.34f;
        if ((lz >= 0.5f) != front) continue;

        float ang = ((float)c + 0.5f) * laneDeg;
        float u01 = (ang - lo) / std::max(1e-6f, hi - lo);
        float fall = u01 < 0.5f ? fallLo + (fallMid - fallLo) * u01 * 2.0f : fallMid + (fallHi - fallMid) * (u01 - 0.5f) * 2.0f;
        if (fall <= 0.003f) continue;

        Vec2 up(cosd(ang), sind(ang)), along(-up.y, up.x);
        float ground = p.surfaceRadius(ang);
        bool water = p.sea && p.seaRadius() > ground;
        float base = water ? p.seaRadius() : ground;
        bool snow = snowsAt(p, ang, ground);

        float h1 = (float)((lh >> 8) & 0xfffu) / 4095.0f, h2 = (float)((lh >> 20) & 0xfffu) / 4095.0f;
        float size = far ? 0.55f + 0.25f * h2 : (front ? 1.0f : 0.85f);         // far things are smaller...
        float v = (snow ? 58.0f + 26.0f * h1 : 560.0f + 140.0f * h1) * (far ? 0.72f : 1.0f);   // ...and slower across the screen
        float P = snow ? 90.0f + 40.0f * h2 : 170.0f + 60.0f * h2;              // from one drop to the next behind it
        float lean = (snow ? snowPush : rainPush) / v * (far ? 0.72f : 1.0f);    // sideways for each unit fallen
        float dens = (snow ? 0.60f : 0.92f) * fall * keep;
        float layerA = (far ? 0.50f : (front ? 1.0f : 0.72f)) * show;
        float splashT = snow || far ? 0.0f : (water ? 0.55f : 0.18f);

        double u = t * (double)v / (double)P + (double)h1 * 9.0;
        double whole = std::floor(u);
        float frac = (float)(u - whole);
        unsigned int serial = (unsigned int)(long long)whole;

        // The drops of the train that are in sight, top down.
        float sTop = base + WX_CEIL - rHi - 40.0f;
        int m = sTop > 0.0f ? std::max(0, (int)floorf(sTop / P - frac)) : 0;
        for (;; m++) {
            float s = (frac + (float)m) * P;                    // how far this one has fallen
            if (s > WX_CEIL + 60.0f + v * splashT) break;
            unsigned int dh = wxHash(lh ^ 0x51ed270bu, serial - (unsigned int)m);
            float e = dens - (float)(dh & 0xfffu) / 4095.0f;
            if (e <= 0.0f) continue;
            float alpha = std::min(1.0f, e / 0.05f) * layerA;
            float d1 = (float)((dh >> 12) & 0x3ffu) / 1023.0f, d2 = (float)((dh >> 22) & 0x3ffu) / 1023.0f;
            // Where it lands: on the ground's far edge (far lanes: behind
            // it, in truth), or somewhere on the strip.
            float depth = far ? 0.0f : (front ? NearField::FRONT_DEPTH * d1 * under : WX_BACK * d1);
            float drop = far ? 0.0f : std::max(0.0f, NearField::groundDrop(depth));
            float sLand = WX_CEIL + drop;
            float side = (d2 - 0.5f) * laneArc * 1.7f;
            Vec2 land = p.center + up * (base - drop) + along * side;

            if (s >= sLand) {
                // Landed: rain only. A sliver that widens and fades, with two
                // drops hopping out of it; on water, a ring.
                float age = (s - sLand) / v;
                if (age >= splashT) break;
                float k = age / splashT;
                if (rLo > base - drop + 30.0f || (land - focus).length() > reach + 20.0f) continue;
                if (((dh >> 7) & 1u) == 0u) continue;           // every other one: the ground is not a drum
                if (water) {
                    float col[3];
                    sprayColor(p, land, col);
                    float rx = (2.0f + 9.0f * k) * size, ry = rx * 0.40f;
                    r.fill(col[0], col[1], col[2], 0.50f * (1.0f - k) * alpha);
                    Vec2 prev = land + along * rx;
                    for (int i = 1; i <= 10; i++) {
                        float a = (float)i / 10.0f * 6.2831853f;
                        Vec2 next = land + along * (cosf(a) * rx) + up * (sinf(a) * ry);
                        r.line(prev.x, prev.y, next.x, next.y, 1.0f * px + 0.25f);
                        prev = next;
                    }
                } else {
                    float rx = (1.2f + 4.0f * k) * size, ry = rx * 0.34f;
                    r.fill(rainCol[0], rainCol[1], rainCol[2], 0.55f * (1.0f - k) * alpha);
                    Vec2 a = land - along * rx, b = land + up * ry, cc = land + along * rx, d = land - up * ry;
                    r.quad(a.x, a.y, b.x, b.y, cc.x, cc.y, d.x, d.y);
                    float hop = sinf(3.14159265f * k) * 5.0f * size, out = (1.5f + 4.5f * k) * size;
                    float dot = std::max(0.6f * px, 0.55f * size);
                    r.fill(rainCol[0], rainCol[1], rainCol[2], 0.70f * (1.0f - k * k) * alpha);
                    Vec2 l = land - along * out + up * hop, rt = land + along * out + up * (hop * 0.8f);
                    r.quad(l.x - dot, l.y, l.x, l.y - dot, l.x + dot, l.y, l.x, l.y + dot);
                    r.quad(rt.x - dot, rt.y, rt.x, rt.y - dot, rt.x + dot, rt.y, rt.x, rt.y + dot);
                }
                drawn++;
                continue;
            }

            // Still falling: `high` over where it will land, and upwind of it by its lean.
            float high = sLand - s;
            if (base - drop + high < rLo - 40.0f) continue;
            float sway = snow ? sinf(s / (18.0f + 14.0f * d1) + d2 * 6.2831853f) * (3.0f + 5.0f * d2) : 0.0f;
            Vec2 at = land + up * high + along * (sway - lean * high);
            if ((at - focus).length() > reach + 40.0f) continue;
            alpha *= smoothstepf(0.0f, 200.0f, s);              // it comes out of the cloud, it does not pop
            if (opens) {
                Vec2 local = at - p.center;
                for (int i = 0; i < opens; i++)
                    if (open[i]->holds(local)) alpha *= 1.0f - open[i]->open;
            }
            if (alpha <= 0.01f) continue;
            if (snow) {
                // A flake: a round speck, a little bigger near the eye, with
                // a faint streak behind it the way it is going (so that a
                // still frame of it, at night above all, reads as something
                // falling and not as stars).
                float rad = std::max(0.75f * px, (1.2f + 1.5f * d1) * size);
                float a = 0.92f * alpha * std::min(1.0f, high / 5.0f);
                float swing = cosf(s / (18.0f + 14.0f * d1) + d2 * 6.2831853f) * (3.0f + 5.0f * d2) / (18.0f + 14.0f * d1);
                Vec2 dir = (along * (lean + swing) - up).normalize(), n(-dir.y, dir.x);
                Vec2 tail = at - dir * (rad * 3.4f);
                r.fill(snowCol[0], snowCol[1], snowCol[2], 0.30f * a);
                r.triangle(tail.x, tail.y, at.x - n.x * rad * 0.8f, at.y - n.y * rad * 0.8f, at.x + n.x * rad * 0.8f, at.y + n.y * rad * 0.8f);
                r.fill(snowCol[0], snowCol[1], snowCol[2], a);
                r.circle(at.x, at.y, rad, far ? 5 : 7);
            } else {
                // A drop: a thin streak along its fall, pointed at the tail.
                Vec2 dir = (along * lean - up).normalize(), n(-dir.y, dir.x);
                float len = std::min(high + 4.0f, (15.0f + 12.0f * d1) * size);
                float half = std::max(0.55f * px, 0.42f * size);
                Vec2 tail = at - dir * len;
                r.fill(rainCol[0], rainCol[1], rainCol[2], 0.50f * alpha);
                r.triangle(tail.x, tail.y, at.x - n.x * half, at.y - n.y * half, at.x + n.x * half, at.y + n.y * half);
            }
            drawn++;
        }
    }
    r.end();
    app.wxDrawn += drawn;
}

// Under rain or snow the sky closes in. Two flat washes in the clouds'
// shadow colour (paler for snow): a heavy one over the sky and all that is
// far off (`sky`: laid before the ground is drawn, so the sun, the other
// worlds and the ranges go grey and dim behind it, and the ground stands
// out in front), and a light one over the whole view, for the dull light.
// (The cloud deck thickens too: drawCloudsPass.) Not down a hole.
static void drawWeatherVeil(float time, bool sky) {
    float k = app.wxFall * surfaceDressing() * (1.0f - 0.85f * app.inHole);
    if (k <= 0.01f) return;
    const Planet& p = dominantPlanet();
    NearField::Frame nf = nearFrame(time);
    float rainA = sky ? 0.62f : 0.15f, snowA = sky ? 0.55f : 0.12f;
    Renderer2D::Color c{0, 0, 0, k * (rainA + (snowA - rainA) * app.wxSnow)};
    float* rgb[3] = {&c.r, &c.g, &c.b};
    for (int i = 0; i < 3; i++) {
        float rain = p.look.cloudDark[i] * 0.70f + p.look.haze[i] * 0.30f;
        float snow = p.look.haze[i] * 0.55f + 0.45f;
        *rgb[i] = (rain + (snow - rain) * app.wxSnow) * std::min(1.0f, nf.light[i]);
    }
    Renderer2D& r = app.renderer;
    r.begin(Mat3(), app.width, app.height);
    r.beginScreenSpace();
    r.triangleV(Vec2(-1, -1), c, Vec2(1, -1), c, Vec2(1, 1), c);
    r.triangleV(Vec2(-1, -1), c, Vec2(1, 1), c, Vec2(-1, 1), c);
    r.endScreenSpace();
    r.end();
}

static void updateShootingStar(float dt) {
    static unsigned int s = 1234567u;
    auto frand = [&]() { s = s * 1664525u + 1013904223u; return (s >> 8) * (1.0f / 16777216.0f); };
    App::ShootingStar& ss = app.shootingStar;

    for (auto& tp : ss.trail) tp.age += dt;
    while (!ss.trail.empty() && ss.trail.front().age > SHOOT_TRAIL_LIFE)
        ss.trail.erase(ss.trail.begin());

    // Gate: on foot, and the body you're standing on has air.
    bool canShow = app.spacewalking && dominantPlanet().atmosphere;
    if (!canShow) { ss.active = false; return; }          // leftover trail still fades

    if (!ss.active) {
        ss.timer -= dt;
        if (ss.timer > 0.0f) return;
        ss.active = true;
        ss.life = 0.0f;
        ss.maxLife = 0.28f + frand() * 0.22f;             // fast dart
        ss.trail.clear();
        ss.spawnFocus = app.astronaut.pos - dominantPlanet().center;
        float travelPx = 90.0f + frand() * 30.0f;          // ~100 px of travel
        float ang = 200.0f + frand() * 140.0f;             // down-ish diagonal
        Vec2 dirU(cosd(ang), sind(ang));
        // Pixel travel -> clip displacement (clip spans the screen as -1..1).
        Vec2 travelClip(dirU.x * travelPx * 2.0f / app.width,
                        dirU.y * travelPx * 2.0f / app.height);
        ss.head = Vec2(-0.6f + frand() * 1.2f, 0.1f + frand() * 0.7f);
        ss.vel = Vec2(travelClip.x / ss.maxLife, travelClip.y / ss.maxLife);
    } else {
        ss.life += dt;
        ss.head += ss.vel * dt;
        if (ss.trail.empty() ||
            (ss.head - ss.trail.back().p).length() > 0.006f)
            ss.trail.push_back({ss.head, 0.0f});
        if (ss.life >= ss.maxLife) {
            ss.active = false;
            ss.timer = 25.0f + frand() * 35.0f;           // next one in 25-60s
        }
    }
}

// Draw the shooting star: a bright moving point plus a streak made of its recent
// positions, each fading with age (newest brightest). Lives on a far background
// plane that drifts slightly with the ship, and is additive against the sky.
static void drawShootingStar() {
    App::ShootingStar& ss = app.shootingStar;
    if (ss.trail.size() < 2 && !ss.active) return;
    if (ss.trail.empty()) return;

    // Subtle parallax: the streak drifts opposite the ship's motion since spawn.
    Vec2 focus = playerPos() - dominantPlanet().center;
    const float K = 0.00004f;
    Vec2 off(-(focus.x - ss.spawnFocus.x) * K, -(focus.y - ss.spawnFocus.y) * K);
    float aspect = (float)app.width / (float)app.height;

    Renderer2D& r = app.renderer;
    r.beginScreenSpace();
    r.setBlend(Renderer2D::Blend::Additive);
    auto alphaOf = [](float age) {
        float a = 1.0f - age / SHOOT_TRAIL_LIFE;
        return a < 0 ? 0 : a;
    };
    for (size_t i = 1; i < ss.trail.size(); i++) {
        const auto& p0 = ss.trail[i - 1];
        const auto& p1 = ss.trail[i];
        float a0 = alphaOf(p0.age), a1 = alphaOf(p1.age);
        if (a0 <= 0.003f && a1 <= 0.003f) continue;
        Vec2 q0(p0.p.x + off.x, p0.p.y + off.y);
        Vec2 q1(p1.p.x + off.x, p1.p.y + off.y);
        Vec2 dir(q1.x - q0.x, q1.y - q0.y);
        float dl = sqrtf(dir.x * dir.x + dir.y * dir.y);
        if (dl < 1e-5f) continue;
        dir.x /= dl; dir.y /= dl;
        // thin trail, width tapering with brightness so the tail thins out
        float w0 = 0.0022f * a0, w1 = 0.0022f * a1;
        Vec2 n0(-dir.y * w0 / aspect, dir.x * w0);
        Vec2 n1(-dir.y * w1 / aspect, dir.x * w1);
        Renderer2D::Color c0{0.78f, 0.86f, 1.0f, 0.7f * a0};
        Renderer2D::Color c1{0.78f, 0.86f, 1.0f, 0.7f * a1};
        Vec2 v0(q0.x + n0.x, q0.y + n0.y), v1(q0.x - n0.x, q0.y - n0.y);
        Vec2 v2(q1.x + n1.x, q1.y + n1.y), v3(q1.x - n1.x, q1.y - n1.y);
        r.triangleV(v0, c0, v1, c0, v2, c1);
        r.triangleV(v1, c0, v3, c1, v2, c1);
    }
    // The point of light itself: stacked additive halos from a wide soft glow
    // down to a hot white core, so it reads as a bright spark, not a dot.
    if (ss.active) {
        Vec2 h(ss.head.x + off.x, ss.head.y + off.y);
        // Ignite: grow from a small dim point up to full size/brightness over
        // the first ~70% of life, then burn out sharply at the end.
        float t = ss.life / ss.maxLife;
        float grow = smoothstepf(0.0f, 0.70f, t);
        float burn = 1.0f - smoothstepf(0.78f, 1.0f, t);
        float env = grow * burn;                  // brightness envelope
        float sizeF = 0.3f + 0.7f * env;          // 30% size -> full
        auto glow = [&](float px, float cr, float cg, float cb, float ca) {
            r.fill(cr, cg, cb, ca * env);
            r.ellipse(h.x, h.y, px * sizeF * 2.0f / app.width,
                      px * sizeF * 2.0f / app.height, 18);
        };
        glow(12.0f, 0.45f, 0.66f, 1.0f, 0.10f);   // wide cool halo
        glow(6.5f,  0.68f, 0.83f, 1.0f, 0.20f);
        glow(3.5f,  0.88f, 0.94f, 1.0f, 0.45f);
        glow(1.8f,  1.0f,  1.0f,  1.0f, 0.85f);   // hot core
    }
    r.setBlend(Renderer2D::Blend::Normal);
    r.endScreenSpace();
}

static void drawStars() {
    Renderer2D& r = app.renderer;
    r.beginScreenSpace();
    float aspect = (float)app.width / (float)app.height;
    for (const auto& st : app.stars) {
        r.fill(st.brightness, st.brightness, st.brightness * 1.05f, 1.0f);
        // Square quad; correct for aspect so stars stay round-ish.
        float hx = st.size / aspect;
        float hy = st.size;
        r.quad(st.x - hx, st.y - hy, st.x + hx, st.y - hy,
               st.x + hx, st.y + hy, st.x - hx, st.y + hy);
    }
    r.endScreenSpace();
}

// Pull the live tunables from the HTML debug panel (window.DBG) into gDebug.
// Most are read straight through; planet density is applied via setDensity only
// when it changes, and max-fuel clamps the current tank if lowered.
static void syncDebugFromJS() {
    gDebug.thrust           = EM_ASM_DOUBLE({ return window.DBG.thrust; });
    gDebug.maxFuel          = EM_ASM_DOUBLE({ return window.DBG.maxFuel; });
    gDebug.beamRange        = EM_ASM_DOUBLE({ return window.DBG.beamRange; });
    gDebug.beamWidth        = EM_ASM_DOUBLE({ return window.DBG.beamWidth; });
    gDebug.atmosphereScale  = EM_ASM_DOUBLE({ return window.DBG.atmosphereScale; });
    gDebug.atmosphereDrag   = EM_ASM_DOUBLE({ return window.DBG.atmosphereDrag; });
    gDebug.atmRayleighH     = EM_ASM_DOUBLE({ return window.DBG.atmRayleighH; });
    gDebug.atmRimH          = EM_ASM_DOUBLE({ return window.DBG.atmRimH; });
    gDebug.atmMieH          = EM_ASM_DOUBLE({ return window.DBG.atmMieH; });
    gDebug.atmSunIntensity  = EM_ASM_DOUBLE({ return window.DBG.atmSunIntensity; });
    gDebug.atmExtinction    = EM_ASM_DOUBLE({ return window.DBG.atmExtinction; });
    gDebug.cloudHeight      = EM_ASM_DOUBLE({ return window.DBG.cloudHeight; });
    gDebug.cloudCoverage    = EM_ASM_DOUBLE({ return window.DBG.cloudCoverage; });
    gDebug.cloudFalloff     = EM_ASM_DOUBLE({ return window.DBG.cloudFalloff; });
    gDebug.cloudGroundClear = EM_ASM_DOUBLE({ return window.DBG.cloudGroundClear !== undefined ? window.DBG.cloudGroundClear : $0; }, gDebug.cloudGroundClear);
    gDebug.spaceHaze        = EM_ASM_DOUBLE({ return window.DBG.spaceHaze; });
    gDebug.nightDarkness    = EM_ASM_DOUBLE({ return window.DBG.nightDarkness; });
    gDebug.nightSoftness    = EM_ASM_DOUBLE({ return window.DBG.nightSoftness; });
    gDebug.cameraGroundZoom = EM_ASM_DOUBLE({ return window.DBG.cameraGroundZoom; });
    gDebug.cameraFraming    = EM_ASM_DOUBLE({ return window.DBG.cameraFraming; });
    gDebug.sunOverride      = EM_ASM_DOUBLE({ return window.DBG.sunOverride !== undefined ? window.DBG.sunOverride : -5; });
    // Newer knobs: fall back to the built-in default when the page predates them.
    gDebug.fuelBurn         = EM_ASM_DOUBLE({ return window.DBG.fuelBurn !== undefined ? window.DBG.fuelBurn : $0; }, gDebug.fuelBurn);
    gDebug.refuelRate       = EM_ASM_DOUBLE({ return window.DBG.refuelRate !== undefined ? window.DBG.refuelRate : $0; }, gDebug.refuelRate);
    gDebug.startFuel        = EM_ASM_DOUBLE({ return window.DBG.startFuel !== undefined ? window.DBG.startFuel : $0; }, gDebug.startFuel);
    gDebug.blowSpeed        = EM_ASM_DOUBLE({ return window.DBG.blowSpeed !== undefined ? window.DBG.blowSpeed : $0; }, gDebug.blowSpeed);
    gDebug.fuelPerCarbon    = EM_ASM_DOUBLE({ return window.DBG.fuelPerCarbon !== undefined ? window.DBG.fuelPerCarbon : $0; }, gDebug.fuelPerCarbon);
    gDebug.cameraHorizon    = EM_ASM_DOUBLE({ return window.DBG.cameraHorizon !== undefined ? window.DBG.cameraHorizon : $0; }, gDebug.cameraHorizon);
    gDebug.horizonHaze      = EM_ASM_DOUBLE({ return window.DBG.horizonHaze !== undefined ? window.DBG.horizonHaze : $0; }, gDebug.horizonHaze);
    gDebug.foreground       = EM_ASM_DOUBLE({ return window.DBG.foreground !== undefined ? window.DBG.foreground : $0; }, gDebug.foreground);
    gDebug.vignette         = EM_ASM_DOUBLE({ return window.DBG.vignette !== undefined ? window.DBG.vignette : $0; }, gDebug.vignette);
    gDebug.motes            = EM_ASM_DOUBLE({ return window.DBG.motes !== undefined ? window.DBG.motes : $0; }, gDebug.motes);
    gDebug.frontVeil        = EM_ASM_DOUBLE({ return window.DBG.frontVeil !== undefined ? window.DBG.frontVeil : $0; }, gDebug.frontVeil);
    gDebug.waterLevel       = EM_ASM_DOUBLE({ return window.DBG.waterLevel !== undefined ? window.DBG.waterLevel : $0; }, gDebug.waterLevel);
    gDebug.waterTint        = EM_ASM_DOUBLE({ return window.DBG.waterTint !== undefined ? window.DBG.waterTint : $0; }, gDebug.waterTint);
    gDebug.holeFloor        = EM_ASM_DOUBLE({ return window.DBG.holeFloor !== undefined ? window.DBG.holeFloor : $0; }, gDebug.holeFloor);
    gDebug.holeDepth        = EM_ASM_DOUBLE({ return window.DBG.holeDepth !== undefined ? window.DBG.holeDepth : $0; }, gDebug.holeDepth);
    gDebug.oreRichness      = EM_ASM_DOUBLE({ return window.DBG.oreRichness !== undefined ? window.DBG.oreRichness : $0; }, gDebug.oreRichness);
    gDebug.oreBurn          = EM_ASM_DOUBLE({ return window.DBG.oreBurn !== undefined ? window.DBG.oreBurn : $0; }, gDebug.oreBurn);
    gDebug.cameraSpeedLook  = EM_ASM_DOUBLE({ return window.DBG.cameraSpeedLook !== undefined ? window.DBG.cameraSpeedLook : $0; }, gDebug.cameraSpeedLook);
    gDebug.walkSpeed        = EM_ASM_DOUBLE({ return window.DBG.walkSpeed !== undefined ? window.DBG.walkSpeed : $0; }, gDebug.walkSpeed);
    gDebug.jumpSpeed        = EM_ASM_DOUBLE({ return window.DBG.jumpSpeed !== undefined ? window.DBG.jumpSpeed : $0; }, gDebug.jumpSpeed);
    gDebug.jetpackThrust    = EM_ASM_DOUBLE({ return window.DBG.jetpackThrust !== undefined ? window.DBG.jetpackThrust : $0; }, gDebug.jetpackThrust);
    gDebug.slideGrip        = EM_ASM_DOUBLE({ return window.DBG.slideGrip !== undefined ? window.DBG.slideGrip : $0; }, gDebug.slideGrip);
    gDebug.crawlers         = EM_ASM_DOUBLE({ return window.DBG.crawlers !== undefined ? window.DBG.crawlers : $0; }, gDebug.crawlers);
    gDebug.bats             = EM_ASM_DOUBLE({ return window.DBG.bats !== undefined ? window.DBG.bats : $0; }, gDebug.bats);
    gDebug.biteHits         = EM_ASM_DOUBLE({ return window.DBG.biteHits !== undefined ? window.DBG.biteHits : $0; }, gDebug.biteHits);
    gDebug.hits             = EM_ASM_DOUBLE({ return window.DBG.hits !== undefined ? window.DBG.hits : $0; }, gDebug.hits);
    gDebug.airHurt          = EM_ASM_DOUBLE({ return window.DBG.airHurt !== undefined ? window.DBG.airHurt : $0; }, gDebug.airHurt);
    gDebug.fallSafe         = EM_ASM_DOUBLE({ return window.DBG.fallSafe !== undefined ? window.DBG.fallSafe : $0; }, gDebug.fallSafe);
    gDebug.fallHurt         = EM_ASM_DOUBLE({ return window.DBG.fallHurt !== undefined ? window.DBG.fallHurt : $0; }, gDebug.fallHurt);
    gDebug.plume            = EM_ASM_DOUBLE({ return window.DBG.plume !== undefined ? window.DBG.plume : $0; }, gDebug.plume);
    gDebug.caveDark         = EM_ASM_DOUBLE({ return window.DBG.caveDark !== undefined ? window.DBG.caveDark : $0; }, gDebug.caveDark);
    gDebug.nightDark        = EM_ASM_DOUBLE({ return window.DBG.nightDark !== undefined ? window.DBG.nightDark : $0; }, gDebug.nightDark);
    gDebug.caveLamp         = EM_ASM_DOUBLE({ return window.DBG.caveLamp !== undefined ? window.DBG.caveLamp : $0; }, gDebug.caveLamp);
    gDebug.caveLampBright   = EM_ASM_DOUBLE({ return window.DBG.caveLampBright !== undefined ? window.DBG.caveLampBright : $0; }, gDebug.caveLampBright);
    gDebug.caveSwordBright  = EM_ASM_DOUBLE({ return window.DBG.caveSwordBright !== undefined ? window.DBG.caveSwordBright : $0; }, gDebug.caveSwordBright);
    gDebug.caveSwordReach   = EM_ASM_DOUBLE({ return window.DBG.caveSwordReach !== undefined ? window.DBG.caveSwordReach : $0; }, gDebug.caveSwordReach);
    gDebug.caveSwordAim     = EM_ASM_DOUBLE({ return window.DBG.caveSwordAim !== undefined ? window.DBG.caveSwordAim : $0; }, gDebug.caveSwordAim);
    gDebug.swordReady       = EM_ASM_DOUBLE({ return window.DBG.swordReady !== undefined ? window.DBG.swordReady : $0; }, gDebug.swordReady);
    gDebug.serpents         = EM_ASM_DOUBLE({ return window.DBG.serpents !== undefined ? window.DBG.serpents : $0; }, gDebug.serpents);
    gDebug.batBack          = EM_ASM_DOUBLE({ return window.DBG.batBack !== undefined ? window.DBG.batBack : $0; }, gDebug.batBack);
    gDebug.idleAfter        = EM_ASM_DOUBLE({ return window.DBG.idleAfter !== undefined ? window.DBG.idleAfter : $0; }, gDebug.idleAfter);
    gDebug.idleZoom         = EM_ASM_DOUBLE({ return window.DBG.idleZoom !== undefined ? window.DBG.idleZoom : $0; }, gDebug.idleZoom);
    gDebug.fish             = EM_ASM_DOUBLE({ return window.DBG.fish !== undefined ? window.DBG.fish : $0; }, gDebug.fish);
    gDebug.infest           = EM_ASM_DOUBLE({ return window.DBG.infest !== undefined ? window.DBG.infest : $0; }, gDebug.infest);
    gDebug.weather          = EM_ASM_DOUBLE({ return window.DBG.weather !== undefined ? window.DBG.weather : $0; }, gDebug.weather);
    gDebug.weatherNow       = EM_ASM_DOUBLE({ return window.DBG.weatherNow !== undefined ? window.DBG.weatherNow : $0; }, gDebug.weatherNow);
    gDebug.weatherKind      = EM_ASM_DOUBLE({ return window.DBG.weatherKind !== undefined ? window.DBG.weatherKind : $0; }, gDebug.weatherKind);
    gDebug.caveJetLight     = EM_ASM_DOUBLE({ return window.DBG.caveJetLight !== undefined ? window.DBG.caveJetLight : $0; }, gDebug.caveJetLight);
    gDebug.flameBlue        = EM_ASM_DOUBLE({ return window.DBG.flameBlue !== undefined ? window.DBG.flameBlue : $0; }, gDebug.flameBlue);
    gDebug.liftDelay        = EM_ASM_DOUBLE({ return window.DBG.liftDelay !== undefined ? window.DBG.liftDelay : $0; }, gDebug.liftDelay);
    gDebug.liftSpool        = EM_ASM_DOUBLE({ return window.DBG.liftSpool !== undefined ? window.DBG.liftSpool : $0; }, gDebug.liftSpool);

    // The gravity knob scales every body together (each keeps its own relative
    // density; the star keeps its mass ratio), then the orbit rates are
    // re-derived so planets still share orbits with ships coasting beside them.
    float dens = EM_ASM_DOUBLE({ return window.DBG.planetDensity; });
    if (dens != gDebug.planetDensity) {
        gDebug.planetDensity = dens;
        for (Planet& p : app.planets) p.applyGlobalDensity(dens);
        updateKeplerSpeeds(app.planets);
        // Keep every body where it is: its orbit now runs at a new rate
        // from here (advanceTo works from the clock).
        for (Planet& p : app.planets) p.orbitStart = p.orbitAngle - (double)p.orbitSpeed * app.worldFrames;
    }
    if (app.lander.fuel > maxFuel()) app.lander.fuel = maxFuel();
}

// Put the ship above a point of a world's surface (angle around the body,
// degrees) with a full tank, co-moving with it.
static void warpAbove(int idx, float angle, float altitude) {
    if (idx < 0 || idx >= (int)app.planets.size() || app.planets[idx].isSun) return;
    Planet& p = app.planets[idx];
    float r = p.visibleRadius(angle) + altitude;     // above the ground, or the water over it
    Lander& l = app.lander;
    l.reset();
    l.pos = p.center + Vec2(cosd(angle), sind(angle)) * r;
    l.vel = p.orbitVel;
    l.rotation = l.targetRotation = angle + 90.0f;
    app.state = PLAYING;
    app.spacewalking = false;
    app.astronaut.active = false;
    app.dominantIdx = app.stuckIdx = idx;
    app.mapMode = false;
    app.camAlt = altitude;
    app.view.focusX = l.pos.x;
    app.view.focusY = l.pos.y;
    app.view.scale = std::fmin(gDebug.cameraGroundZoom, app.height * gDebug.cameraFraming / altitude);
    Vec2 g = l.gravityAt(p, l.pos);
    app.view.rotation = 90.0f - atan2d(g.y, g.x);
}

// Dev aid (debug panel "Warp to"): drop the ship above a world's day side.
// Lets you tour a generated system without flying every leg. Exported to JS as
// Module._debugWarpTo(index).
extern "C" EMSCRIPTEN_KEEPALIVE void debugWarpTo(int idx) {
    if (idx < 0 || idx >= (int)app.planets.size() || app.planets[idx].isSun) return;
    const Planet& p = app.planets[idx];
    Vec2 toSun = (sunWorldPos() - p.center).normalize();
    warpAbove(idx, atan2d(toSun.y, toSun.x) + 30.0f, 1800.0f);     // mid-morning light
}

// Dev hook: the same, above a chosen point of the surface (angle around the
// body, degrees) at a chosen altitude — for looking at one particular piece of
// terrain. Module._debugWarpAngle(index, angle, altitude).
extern "C" EMSCRIPTEN_KEEPALIVE void debugWarpAngle(int idx, float angle, float altitude) {
    warpAbove(idx, angle, altitude < 20.0f ? 20.0f : altitude);
}

// Dev hook: put the ship out in space coming at a world (for trying the
// autopilot): `distance` from its center at `angle` round it (degrees),
// closing at `speed` (units a frame), on a line that passes `offset` units to
// one side of the center. Module._debugApproach(index, angle, distance, speed, offset).
extern "C" EMSCRIPTEN_KEEPALIVE void debugApproach(int idx, float angle, float distance, float speed, float offset) {
    if (idx < 0 || idx >= (int)app.planets.size() || app.planets[idx].isSun) return;
    warpAbove(idx, angle, 2000.0f);
    const Planet& p = app.planets[idx];
    Lander& l = app.lander;
    Vec2 out(cosd(angle), sind(angle)), side(-out.y, out.x);
    l.pos = p.center + out * distance + side * offset;
    l.vel = p.orbitVel - out * speed;
    l.rotation = l.targetRotation = atan2d(-out.x, out.y);      // nose at the world
    app.dominantIdx = dominantBody(l.pos);
    app.camAlt = distance - p.baseRadius;
    app.view.focusX = l.pos.x;
    app.view.focusY = l.pos.y;
    autoReset();
}

// Dev hook: put the astronaut (on foot) beside one of the dominant world's
// cave props — for looking at / testing a particular part of a cave. Returns
// how many props there are (so a test can walk the list); index < 0 just asks.
// Module._debugTeleportProp(index).
extern "C" EMSCRIPTEN_KEEPALIVE int debugTeleportProp(int idx) {
    Planet& p = dominantPlanet();
    int n = (int)p.caveProps.size();
    if (idx < 0 || idx >= n) return n;
    const Planet::CaveProp& q = p.caveProps[idx];
    Vec2 at = p.center + q.local + Vec2(cosd(q.dir), sind(q.dir)) * 20.0f;
    app.astronaut.spawn(at);
    app.spacewalking = true;
    return n;
}
// Dev hook: put the astronaut (on foot) beside one of the dominant world's
// chests. Returns how many there are; index < 0 just asks.
// Module._debugChest(index).
extern "C" EMSCRIPTEN_KEEPALIVE int debugChest(int idx) {
    Planet& p = dominantPlanet();
    int n = (int)p.chests.size();
    if (idx < 0 || idx >= n) return n;
    const Planet::Chest& c = p.chests[idx];
    Vec2 up(cosd(c.dir), sind(c.dir)), side(-up.y, up.x);
    // To one side of it, on whichever has the room (when the fine layer is
    // there to ask).
    Vec2 at = p.center + c.local + up * 8.0f + side * 32.0f;
    if (p.carve.ready() && p.carve.contains(c.local, 60.0f))
        for (float s : {32.0f, -32.0f, 20.0f, -20.0f}) {
            at = p.center + c.local + up * 8.0f + side * s;
            if (p.rockAt(at + up * 10.0f) < -6.0f) break;
        }
    app.astronaut.spawn(at);
    app.spacewalking = true;
    return n;
}
// Dev hook: put the astronaut (on foot) on the floor of one of the dominant
// world's cave rooms (Planet::caveRooms). Returns how many there are; index
// < 0 just asks. Module._debugCaveRoom(index).
extern "C" EMSCRIPTEN_KEEPALIVE int debugCaveRoom(int idx) {
    Planet& p = dominantPlanet();
    int n = (int)p.caveRooms.size();
    if (idx < 0 || idx >= n) return n;
    const Planet::CaveRoom& r = p.caveRooms[idx];
    Vec2 up(cosd(r.dir), sind(r.dir));
    app.astronaut.spawn(p.center + r.local + up * 16.0f);
    app.spacewalking = true;
    return n;
}
// What a cave room is: its depth * 10000 + its cave * 100 + its kind * 4
// (Planet::CaveRoom::Kind) + 2 if it is in the network under a cave + 1 if
// it is a dead end; -1 if there is no such room. Module._debugCaveRoomInfo(index).
extern "C" EMSCRIPTEN_KEEPALIVE int debugCaveRoomInfo(int idx) {
    const Planet& p = dominantPlanet();
    if (idx < 0 || idx >= (int)p.caveRooms.size()) return -1;
    const Planet::CaveRoom& r = p.caveRooms[idx];
    return (int)std::max(0.0f, r.depth) * 10000 + r.cave * 100 + (int)r.kind * 4 + (r.deep ? 2 : 0) + (r.end ? 1 : 0);
}
// What a chest is: its depth below the ground line * 10, + 2 if it holds a
// charm for you now, + 1 if it has been opened; -1 if there is no such chest.
// Module._debugChestInfo(index).
extern "C" EMSCRIPTEN_KEEPALIVE int debugChestInfo(int idx) {
    const Planet& p = dominantPlanet();
    if (idx < 0 || idx >= (int)p.chests.size()) return -1;
    return (int)std::max(0.0f, p.chests[idx].depth) * 10 + (chestLoot(app.dominantIdx, idx).charm >= 0 ? 2 : 0) +
           (chestOpened(app.dominantIdx, idx) ? 1 : 0);
}
// The best a chest can hold (-1 no stone, 0 common, 1 rare, 2 legendary) * 100
// + what it holds for you now (the charm's id + 1, or 0): -1 if there is no
// such chest. Module._debugChestTier(index).
extern "C" EMSCRIPTEN_KEEPALIVE int debugChestTier(int idx) {
    const Planet& p = dominantPlanet();
    if (idx < 0 || idx >= (int)p.chests.size()) return -1;
    return (chestTier(app.dominantIdx, idx) + 1) * 100 + chestLoot(app.dominantIdx, idx).charm + 1;
}
// Open the chest in reach, as E does. 1 if there was one. Module._debugOpenChest().
extern "C" EMSCRIPTEN_KEEPALIVE int debugOpenChest() {
    if (app.nearChest < 0) return 0;
    openChest(app.nearChest);
    return 1;
}
// Give a charm, and wear it (wear > 0: in the first free slot, or the last
// if there is none). id < 0 takes them all away. Module._debugCharm(id, wear).
extern "C" EMSCRIPTEN_KEEPALIVE void debugCharm(int id, int wear) {
    if (id < 0) {
        app.charmsOwned = 0;
        for (int s = 0; s < Charm::SLOTS; s++) app.charmSlot[s] = -1;
    } else if (id < Charm::COUNT) {
        app.charmsOwned |= 1u << id;
        if (wear > 0 && !wears(id)) {
            int slot = Charm::SLOTS - 1;
            for (int s = Charm::SLOTS - 1; s >= 0; s--)
                if (app.charmSlot[s] < 0) slot = s;
            app.charmSlot[slot] = id;
        }
    }
    saveCharms();
}
// Dev hook: put the astronaut (on foot) on the surface of the dominant world
// at an angle (degrees). Module._debugTeleportAngle(angle).
extern "C" EMSCRIPTEN_KEEPALIVE void debugTeleportAngle(float angle) {
    Planet& p = dominantPlanet();
    float r = p.surfaceRadius(angle) + 6.0f;
    app.astronaut.spawn(Vec2(p.center.x + cosd(angle) * r, p.center.y + sind(angle) * r));
    app.spacewalking = true;
}
// Dev hook: on foot, `height` units up in the air over the ground at an
// angle (degrees), still, to fall (for looking at fall damage: GAME_DUMP.fall).
// Module._debugDrop(angle, height).
extern "C" EMSCRIPTEN_KEEPALIVE void debugDrop(float angle, float height) {
    debugTeleportAngle(angle);
    Planet& p = dominantPlanet();
    float r = p.surfaceRadius(angle) + 6.0f + height;
    app.astronaut.pos = Vec2(p.center.x + cosd(angle) * r, p.center.y + sind(angle) * r);
    app.astronaut.vel = Vec2(0, 0);
    app.astronaut.grounded = false;
    app.airTime = 0.0f;
}
// Dev hook: where the nth plant of one of this world's species grows (the
// angle round the world, degrees; -1000 if there is none), for looking at a
// species. Module._debugFindPlant(species, nth).
extern "C" EMSCRIPTEN_KEEPALIVE float debugFindPlant(int species, int nth) {
    const Planet& p = dominantPlanet();
    for (const Planet::Harvestable& h : p.harvest)
        if (h.kind == Planet::Harvestable::Plant && h.species == species && nth-- <= 0) return h.angle;
    return -1000.0f;
}
// Dev hook: the nearest shore to the player on the world they are at — the
// angle (degrees) where the ground meets the water, looking one way round
// (dir > 0), the other (dir < 0) or both (0). `into` moves the answer that
// many world units on into the water (negative: back onto the land). Returns
// -1000 on a dry world. Module._debugFindWater(dir, into).
extern "C" EMSCRIPTEN_KEEPALIVE float debugFindWater(int dir, float into) {
    const Planet& p = dominantPlanet();
    if (!p.sea) return -1000.0f;
    Vec2 pp = playerPos();
    float a0 = atan2d(pp.y - p.center.y, pp.x - p.center.x);
    float degPerUnit = 360.0f / (6.2831853f * p.baseRadius);
    float step = 10.0f * degPerUnit;
    bool startWet = p.overWater(a0);
    for (float off = step; off < 360.0f; off += step) {
        for (int sgn = -1; sgn <= 1; sgn += 2) {
            if (dir != 0 && sgn != (dir > 0 ? 1 : -1)) continue;
            float a = a0 + sgn * off;
            if (p.overWater(a) != startWet) {
                // `into` always heads into the water, whichever side we came from.
                float toWater = startWet ? -sgn : sgn;
                return a + toWater * into * degPerUnit;
            }
        }
    }
    return -1000.0f;
}
// Dev hook: put the ship down, parked, at an angle (degrees) on the dominant
// world — on the ground, or afloat if that is water. Module._debugParkAt(angle).
extern "C" EMSCRIPTEN_KEEPALIVE void debugParkAt(float angle) {
    Planet& p = dominantPlanet();
    float r = p.visibleRadius(angle) + 6.0f;
    app.lander.reset();
    app.lander.pos = Vec2(p.center.x + cosd(angle) * r, p.center.y + sind(angle) * r);
    app.lander.rotation = app.lander.targetRotation = angle + 90.0f;
    app.lander.vel = p.orbitVel;
    app.lander.land(p);
    app.stuckIdx = app.dominantIdx;
    app.state = LANDED;
    app.spacewalking = false;
    app.astronaut.active = false;
}
// Dev hook: cut a straight shaft `depth` deep and `radius` wide (bite
// radius) into the dominant world, from the surface at an angle (degrees) —
// the same bites the cutter makes, without driving it. A depth under the
// radius leaves a shallow dish. Module._debugDigShaft(angle, depth, radius).
extern "C" EMSCRIPTEN_KEEPALIVE void debugDigShaft(float angle, float depth, float radius) {
    Planet& p = dominantPlanet();
    if (radius < 2.0f) radius = 2.0f;
    Vec2 out(cosd(angle), sind(angle));
    float surf = p.surfaceRadius(angle);
    // Bite centers from the bottom one (its lowest point at `depth`) up to
    // one sitting at the surface.
    float z = depth - radius;
    NearField::Frame nf = nearFrame(0.0f);
    for (int n = 0; n < 400; n++) {
        p.dig(p.center + out * (surf - z), radius);
        if (z < radius) NearField::uproot(p, nf, p.center + out * (surf - z), radius + 4.0f);
        if (z <= 0.0f) break;
        z = z - 6.0f > 0.0f ? z - 6.0f : 0.0f;
    }
    if (app.dominantIdx == app.activeFieldIdx) {
        p.focusCarve(p.center + out * surf);
        carveRefocused(p);
    }
}
// Dev hook: reveal every buried ore clump within `range` of the astronaut —
// for looking at how ore is spread through the ground. Returns how many.
// Module._debugRevealOre(range).
extern "C" EMSCRIPTEN_KEEPALIVE int debugRevealOre(float range) {
    Planet& p = dominantPlanet();
    if (app.dominantIdx != app.activeFieldIdx || !p.carve.ready()) return 0;
    return Deposits::revealAll(p, app.astronaut.pos, range);
}
// Dev hook: the ore still in the ground within `range` of you, as the
// scanner would find it: window.ORE_SURVEY = [[kind, along, depth], ...]
// (kind as Planet::Ore::Kind, along = signed distance round the ground from
// you, depth under the surface there). Returns how many.
// Module._debugOreSurvey(range).
extern "C" EMSCRIPTEN_KEEPALIVE int debugOreSurvey(float range) {
    Planet& p = dominantPlanet();
    static Deposits::ScanHit hits[2000];
    Vec2 me = playerPos();
    int n = Deposits::scan(p, me, range, hits, 2000);
    Vec2 ml = me - p.center;
    float meAng = atan2d(ml.y, ml.x);
    std::string out = "[";
    for (int k = 0; k < n; k++) {
        Vec2 l = hits[k].drawn - p.center;
        float a = atan2d(l.y, l.x);
        float da = std::remainder(a - meAng, 360.0f);
        float depth = p.surfaceRadius(a) - l.length();
        char b[64];
        snprintf(b, sizeof(b), "%s[%d,%.0f,%.0f]", k ? "," : "", (int)hits[k].kind, da * DEG2RAD * p.baseRadius, depth);
        out += b;
    }
    out += "]";
    EM_ASM({ window.ORE_SURVEY = JSON.parse(UTF8ToString($0)); }, out.c_str());
    return n;
}
// Dev hook: go and stand at trading post `idx` of the dominant world — the
// ship parked a little way off, the astronaut on foot `offset` world units
// along the ground from the stall. Returns how many posts the world has
// (idx < 0 just asks). Module._debugVisitOutpost(idx, offset).
extern "C" EMSCRIPTEN_KEEPALIVE int debugVisitOutpost(int idx, float offset) {
    Planet& p = dominantPlanet();
    int n = (int)p.outposts.size();
    if (idx < 0 || idx >= n) return n;
    float perDeg = p.baseRadius * DEG2RAD;
    float a = p.outposts[idx].angle;
    debugParkAt(a - POST_PARK / perDeg);
    debugTeleportAngle(a + offset / perDeg);
    return n;
}
// The dominant world's rooms, for the dump: [x, y, rot, mine, buried, hp] each (planet-local).
static std::string roomsDump() {
    std::string t = "[";
    const Planet& p = dominantPlanet();
    for (size_t k = 0; k < p.rooms.size(); k++) {
        const Planet::Room& r = p.rooms[k];
        char buf[128];
        snprintf(buf, sizeof(buf), "%s[%.2f,%.2f,%.3f,%d,%d,%.3f]", k ? "," : "", r.local.x, r.local.y, r.rot, r.mine ? 1 : 0,
                 r.buried ? 1 : 0, r.hp);
        t += buf;
    }
    return t + "]";
}
// Dev hook: put a room up where the pointer would (a world point, planet-local
// offsets from the astronaut: `along` the ground, `up`). Returns 1 if built.
// Module._debugRoom(along, up)
extern "C" EMSCRIPTEN_KEEPALIVE int debugRoom(float along, float upBy) {
    if (!app.spacewalking) return 0;
    const Planet& p = dominantPlanet();
    Vec2 up = (app.astronaut.pos - p.center).normalize(), side(-up.y, up.x);
    Planet::Room r;
    std::string why;
    if (!roomSpot(app.astronaut.pos + side * along + up * upBy, r, why)) { notice(why); return 0; }
    placeRoom(r);
    return 1;
}
// Dev hook: move the astronaut `along` the ground and `up` from where they
// stand, at rest (to set them down on a roof, say). Module._debugNudge(along, up)
extern "C" EMSCRIPTEN_KEEPALIVE void debugNudge(float along, float upBy) {
    if (!app.spacewalking) return;
    const Planet& p = dominantPlanet();
    Vec2 up = (app.astronaut.pos - p.center).normalize(), side(-up.y, up.x);
    app.astronaut.pos = app.astronaut.pos + side * along + up * upBy;
    app.astronaut.vel = Vec2(0, 0);
    app.astronaut.grounded = false;
}
// Dev hook: save now, as landing or a trade would. Module._debugSave().
extern "C" EMSCRIPTEN_KEEPALIVE void debugSave() { saveGame(); }
// Dev hook: XP as if from kills (n < 0 starts over at 0). Returns the
// level, and window.XP_NOW = [xp, level, maxHits, hits]. Module._debugXp(n).
extern "C" EMSCRIPTEN_KEEPALIVE int debugXp(int n) {
    if (n < 0) app.xp = 0;
    else if (n > 0) gainXp(n);
    EM_ASM({ window.XP_NOW = new Array($0, $1, $2, $3); }, app.xp, playerLevel(), maxHits(), app.hits);
    return playerLevel();
}
// Dev hook: hand the player things to trade with. `what` is an inventory
// item id, 100 for cows in the hold, 200 for credits. Module._debugGive(what, n).
extern "C" EMSCRIPTEN_KEEPALIVE void debugGive(int what, int amount) {
    if (what == 200) addCredits(amount);
    else if (what == 300) addItem(Items::FLARE, amount);
    else if (what == Trade::COW) app.cargo = std::min(maxCargo(), app.cargo + amount);
    else if (what >= 0 && what < App::ITEM_COUNT) {
        int put = addItem(what, amount);
        if (put < amount) addItem(what, amount - put, true);
    }
    if (app.tradePost >= 0) pushTrade();
}
// A press on one of the item bar's slots (on foot only): Module._barUseSlot(slot).
extern "C" EMSCRIPTEN_KEEPALIVE void barUseSlot(int slot) { barUse(slot, true); }
// Dev hook: take a hand tool. Module._selectTool(mode): 0 the beam, 1 the blade.
extern "C" EMSCRIPTEN_KEEPALIVE void selectTool(int mode) {
    if (app.spacewalking && mode >= 0 && mode < BAR_HELD && (mode != TOOL_SWORD || hasBlade())) { app.toolMode = mode; app.placing = false; }
}
// Dev hook: the beam's heat from digging (0..1; 1 overheats it). Module._debugCutHeat(h)
extern "C" EMSCRIPTEN_KEEPALIVE void debugCutHeat(float h) {
    app.cutHeat = std::clamp(h, 0.0f, 1.0f);
    app.cutOverheat = app.cutHeat >= 1.0f;
    app.cutWarm = 0.0f;
}
// Dev hook: the ship's tank, clamped to its size. Module._debugSetFuel(f)
extern "C" EMSCRIPTEN_KEEPALIVE void debugSetFuel(float f) { app.lander.fuel = std::clamp(f, 0.0f, maxFuel()); }
// Dev hook: how broken the ship is (2 hull and engine, 1 engine, 0 mended:
// see "The ship comes down broken"). Module._debugBroken(n)
extern "C" EMSCRIPTEN_KEEPALIVE void debugBroken(int n) {
    app.broken = std::clamp(n, 0, 2);
    if (app.broken >= 2 && app.toolMode == TOOL_SWORD) app.toolMode = 0;
    if (app.tradePost >= 0) pushTrade();
}
// Dev hook: every upgrade at `level` (clamped to each one's top), or the
// whole ladder climbed with level >= 9 (the star drive included).
// Module._debugUpgrade(level).
extern "C" EMSCRIPTEN_KEEPALIVE void debugUpgrade(int level) {
    for (int i = 0; i < Trade::UPGRADES; i++) {
        if (i == Trade::StarDrive && level < 9) continue;
        app.upgrades[i] = std::clamp(level, 0, Trade::maxLevel(i));
    }
    applyUpgrades();
    if (app.tradePost >= 0) pushTrade();
}
// Dev hook (the debug panel's Equipment rows): one upgrade (Trade::Upgrade)
// at `level`, clamped to 0..its top — taking it away as well as giving it.
// Returns the level it is now; level < 0 just reports it.
// Module._debugSetUpgrade(id, level)
extern "C" EMSCRIPTEN_KEEPALIVE int debugSetUpgrade(int id, int level) {
    if (id < 0 || id >= Trade::UPGRADES) return -1;
    if (level >= 0) {
        app.upgrades[id] = std::clamp(level, 0, Trade::maxLevel(id));
        applyUpgrades();
        // (A smaller tank or hold: what is over the new size stays until used.)
        if (app.lander.fuel > maxFuel()) app.lander.fuel = maxFuel();
        if (app.tradePost >= 0) pushTrade();
    }
    return app.upgrades[id];
}
// How many levels an upgrade has. Module._debugUpgradeLevels(id)
extern "C" EMSCRIPTEN_KEEPALIVE int debugUpgradeLevels(int id) { return Trade::maxLevel(id); }
// The infested worlds, for GAME_DUMP: the world you are at (its nests as
// they stand, with where each is on the screen) and which worlds of the
// system the infestation took.
static std::string infestDump() {
    const Planet& p = dominantPlanet();
    Mat3 vm = app.view.matrix(app.width, app.height);
    Vec2 pp = playerPos();
    float pa = atan2d(pp.y - p.center.y, pp.x - p.center.x);
    char buf[256];
    snprintf(buf, sizeof(buf), ",\"infest\":{\"here\":%d,\"left\":%d,\"total\":%d,\"sick\":%.3f,\"thanked\":%d,\"cheer\":%.1f,\"worlds\":[",
             p.infested ? 1 : 0, Infestation::alive(p), (int)p.nests.size(), p.sick, p.thanked ? 1 : 0, p.cheer);
    std::string s = buf;
    bool first = true;
    for (int i = 0; i < (int)app.planets.size(); i++) {
        if (!app.planets[i].infested) continue;
        s += (first ? "" : ",") + std::to_string(i);
        first = false;
    }
    s += "],\"nests\":[";
    for (int i = 0; i < (int)p.nests.size(); i++) {
        const Planet::Nest& n = p.nests[i];
        Vec2 clip = vm.transform(Infestation::heart(p, n));
        snprintf(buf, sizeof(buf), "%s{\"i\":%d,\"angle\":%.3f,\"along\":%.0f,\"x\":%.0f,\"y\":%.0f,\"hp\":%d,\"tell\":%.2f,\"dead\":%.1f}",
                 i ? "," : "", i, n.angle, (std::fmod(n.angle - pa + 540.0f, 360.0f) - 180.0f) * p.baseRadius * DEG2RAD,
                 (clip.x * 0.5f + 0.5f) * app.width, (1.0f - (clip.y * 0.5f + 0.5f)) * app.height, n.hp, n.tell, n.dead);
        s += buf;
    }
    return s + "]}";
}
// Dev hook: the index of the nth world of this system the infestation took
// (freed or not), or -1. Module._debugInfested(nth)
extern "C" EMSCRIPTEN_KEEPALIVE int debugInfested(int nth) {
    for (int i = 0; i < (int)app.planets.size(); i++)
        if (app.planets[i].infested && nth-- == 0) return i;
    return -1;
}
// Dev hook: stand the astronaut `off` units along the ground from nest i of
// the world you are at (+ = screen right). Returns how many nests it has
// (i < 0 just asks). Module._debugNest(i, off)
extern "C" EMSCRIPTEN_KEEPALIVE int debugNest(int i, float off) {
    Planet& p = dominantPlanet();
    if (i >= 0 && i < (int)p.nests.size())
        debugTeleportAngle(p.nests[i].angle + off / (std::max(1.0f, p.baseRadius) * DEG2RAD));
    return (int)p.nests.size();
}
// Dev hook: n cuts of the blade on nest i of the world you are at, as yours.
// Returns the cuts it has left. Module._debugCutNest(i, n)
extern "C" EMSCRIPTEN_KEEPALIVE int debugCutNest(int i, int n) {
    Planet& p = dominantPlanet();
    if (i < 0 || i >= (int)p.nests.size()) return -1;
    for (int k = 0; k < n; k++) cutNest(i, Vec2(0, 0));
    return p.nests[i].hp;
}
// Dev hook: bring a night crawler up `along` units along the ground from the
// astronaut (+ = screen right), whatever the hour. Returns how many there are.
// Module._debugSpawnCrawler(along)
extern "C" EMSCRIPTEN_KEEPALIVE int debugSpawnCrawler(float along) {
    if (!app.spacewalking) return -1;
    Planet& p = dominantPlanet();
    if (app.crawlerPlanet != app.dominantIdx) { app.crawlers.clear(); app.crawlerPlanet = app.dominantIdx; }
    Vec2 me = app.astronaut.pos - p.center;
    float a = atan2d(me.y, me.x) + along / me.length() * RAD2DEG;
    Vec2 up(cosd(a), sind(a));
    float r = p.surfaceRadius(a) + 30.0f;
    int k = 0;
    while (k < 120 && p.rockAt(p.center + up * r) < -Crawler::FOOT_R) { r -= 2.0f; k++; }
    Crawler c;
    c.spawn(up * r, (unsigned int)(fxRand() * 1e6f) + 1u, 1.3f);
    app.crawlers.push_back(c);
    crawlerDirt(p, c.local, 10);
    return (int)app.crawlers.size();
}

// Dev hook: a sea serpent now, near the astronaut (who should be in deep
// water). Returns how many there are, 0 if the water here will not hold one.
// Module._debugFall(angleDeg): how hard rain or snow is coming down at that
// angle round the world you are at, 0..1; + 2 where what falls is snow.
extern "C" EMSCRIPTEN_KEEPALIVE float debugFall(float angleDeg) {
    const Planet& p = dominantPlanet();
    return fallAt(p, angleDeg) + (snowsAt(p, angleDeg) ? 2.0f : 0.0f);
}

// Module._debugFindFish(big): the angle round the world you are at where the
// nearest school of fish to the player lives (degrees; -1000 if it has none).
// `big` = 1: where the nearest of the big ones lives instead.
extern "C" EMSCRIPTEN_KEEPALIVE float debugFindFish(int big) {
    const Planet& p = dominantPlanet();
    Vec2 me = playerPos() - p.center;
    return Fish::nearest(p, atan2d(me.y, me.x), gDebug.fish, big != 0);
}

// Module._debugSpawnSerpent()
extern "C" EMSCRIPTEN_KEEPALIVE int debugSpawnSerpent() {
    if (!app.spacewalking) return -1;
    Planet& p = dominantPlanet();
    if (app.crawlerPlanet != app.dominantIdx) return -1;
    return spawnSerpent(p, app.astronaut.pos - p.center) ? (int)app.serpents.size() : 0;
}

// Dev hook: set the progress flags (App::Flag bits) and the suit meter.
// Module._debugProgress(flags, suit) — suit < 0 leaves it.
extern "C" EMSCRIPTEN_KEEPALIVE void debugProgress(int flags, float suit) {
    app.flags = (unsigned int)flags;
    if (suit >= 0.0f) app.suit = suit;
}
// Dev hook: Module._debugHits(n) sets the hits left (0 kills you, on foot).
extern "C" EMSCRIPTEN_KEEPALIVE void debugHits(int n) {
    if (n <= 0) { app.hits = 1; hurt(1, DIED_HURT); return; }
    app.hits = std::min(n, maxHits());
}
// Kind and depth below the ground line of prop `idx` (kind * 10000 + depth),
// or -1: lets a test pick out, say, the deepest crystal.
extern "C" EMSCRIPTEN_KEEPALIVE int debugPropInfo(int idx) {
    const Planet& p = dominantPlanet();
    if (idx < 0 || idx >= (int)p.caveProps.size()) return -1;
    const Planet::CaveProp& q = p.caveProps[idx];
    float under = p.surfaceRadius(atan2d(q.local.y, q.local.x)) - q.local.length();
    return (int)q.kind * 10000 + (int)(under < 0.0f ? 0.0f : under);
}

// Dev aid: snapshot the simulation into window.GAME_DUMP (JSON-able object) for
// tests and console poking. Call Module._debugDump() then read the global.
// Dev: how far straight down from the astronaut's center the first rock is,
// and how far the astronaut is below the terrain's outline at their angle.
static float dbgFloorGap() {
    const Planet& p = dominantPlanet();
    Vec2 up = (app.astronaut.pos - p.center).normalize();
    for (float k = 0.0f; k <= 400.0f; k += 1.0f)
        if (p.rockAt(app.astronaut.pos - up * k) > 0.0f) return k;
    return 400.0f;
}
static float dbgBelowLine() {
    const Planet& p = dominantPlanet();
    Vec2 a = app.astronaut.pos;
    return p.surfaceRadius(atan2d(a.y - p.center.y, a.x - p.center.x)) - dist(a.x, a.y, p.center.x, p.center.y);
}

// Dev: where new players come down on the home world (window.DROP_SURVEY).
// `posts`: each post, the sun over it now, whether it stands in the snow, and
// the most carbon growing in sight of a place beside it. `hours`: for the sun
// at each degree round the sky, the post dropSpot would pick and how good the
// pick is (dropPost), and the post with the highest sun (the rule before
// 2026-12-04). `turn`: degrees a minute the sun moves.
extern "C" EMSCRIPTEN_KEEPALIVE void debugDropSurvey() {
    const Planet& p = homePlanet();
    Vec2 toSun = (sunWorldPos() - p.center).normalize();
    float turn = p.orbitParent == app.sunIdx ? p.orbitSpeed * 3600.0f : 0.0f;
    char buf[200];
    snprintf(buf, sizeof(buf), "{\"turn\":%.3f,\"sun\":%.2f,\"posts\":[", turn, atan2d(toSun.y, toSun.x));
    std::string out = buf;
    for (int i = 0; i < (int)p.outposts.size(); i++) {
        const Planet::Outpost& o = p.outposts[i];
        int carbon = 0, places = 0;
        for (const DropPlace& d : dropPlaces(p, i)) { carbon = std::max(carbon, d.carbon); places += d.carbon >= DROP_GREEN; }
        snprintf(buf, sizeof(buf), "%s{\"i\":%d,\"angle\":%.2f,\"snow\":%d,\"sun\":%.2f,\"carbon\":%d,\"green\":%d}", i ? "," : "", i, o.angle,
                 o.snow ? 1 : 0, cosd(o.angle) * toSun.x + sind(o.angle) * toSun.y, carbon, places);
        out += buf;
    }
    out += "],\"hours\":[";
    for (int deg = 0; deg < 360; deg++) {
        float score = 0.0f;
        int pick = dropPost(p, (float)deg, turn, &score), high = 0;
        for (int i = 1; i < (int)p.outposts.size(); i++)
            if (cosd(p.outposts[i].angle - deg) > cosd(p.outposts[high].angle - deg)) high = i;
        snprintf(buf, sizeof(buf), "%s[%d,%.2f,%d]", deg ? "," : "", pick, score, high);
        out += buf;
    }
    out += "]}";
    EM_ASM({ window.DROP_SURVEY = JSON.parse(UTF8ToString($0)); }, out.c_str());
}

// A test's look up the column over the astronaut: what rockAt makes of it,
// and its parts (terrain, dug, built), every 8 units.
extern "C" EMSCRIPTEN_KEEPALIVE void debugProbeUp() {
    const Planet& p = dominantPlanet();
    Vec2 a = app.astronaut.pos, up = (a - p.center).normalize();
    for (float t = 0.0f; t <= 160.0f; t += 8.0f) {
        Vec2 q = a + up * t, l = q - p.center;
        printf("probe %5.0f rock %8.1f terr %8.1f carve %8.1f fill %8.1f\n", t, p.rockAt(q), p.terrainAt(q),
               p.carve.sample(l), p.carve.fillSample(l));
    }
}

// A test's look at the pocket test (pocketAt) where the astronaut stands: the
// answer, how much it walked and how long a hundred runs take.
extern "C" EMSCRIPTEN_KEEPALIVE void debugSeal() {
    const Planet& p = dominantPlanet();
    Vec2 up = (app.astronaut.pos - p.center).normalize(), from = app.astronaut.pos + up * Astronaut::BODY_UP;
    double t0 = emscripten_get_now();
    Pocket k;
    for (int i = 0; i < 100; i++) k = pocketAt(p, from);
    double ms = (emscripten_get_now() - t0) / 100.0;
    printf("seal sealed %d leak %d gap %.1f at %.1f %.1f cells %d ms %.3f\n", (int)k.sealed, (int)k.leak, k.gap,
           p.center.x + k.leakAt.x, p.center.y + k.leakAt.y, k.cells, ms);
}

// A test's hazard: the kind of world this one counts as from here on (its
// looks stay; hazardRate reads it). Module._debugArchetype(5): toxic air.
extern "C" EMSCRIPTEN_KEEPALIVE void debugArchetype(int a) { dominantPlanet().archetype = a; }

// A test's dirt (updateBuild): this many loads, the Dirt slot on the bar.
extern "C" EMSCRIPTEN_KEEPALIVE void debugDirt(int n) {
    app.dirt = std::clamp(n, 0, DIRT_MAX);
    app.dirtEver = true;
}

extern "C" EMSCRIPTEN_KEEPALIVE void debugDump() {
    std::string bodies = "[";
    for (int i = 0; i < (int)app.planets.size(); i++) {
        const Planet& p = app.planets[i];
        char buf[512];
        // (gm: its pull; parent, orb: what it goes round and how far out; top:
        // the top of its air; noise: how high its ground can stand; ro, tidal:
        // where the autopilot orbits it, and whether it must pick the way round.)
        AutoOrbit o = p.isSun ? AutoOrbit{0.0f, 0.0f, 0.0f, false, 1} : autoOrbit(i);
        snprintf(buf, sizeof(buf), "%s{\"i\":%d,\"name\":\"%s\",\"given\":\"%s\",\"x\":%.1f,\"y\":%.1f,\"vx\":%.3f,\"vy\":%.3f,\"r\":%.0f,\"found\":%d,\"visited\":%d,"
                 "\"sun\":%d,\"gm\":%.0f,\"parent\":%d,\"orb\":%.0f,\"top\":%.0f,\"noise\":%.0f,\"ro\":%.0f,\"low\":%.0f,\"peak\":%.0f,\"tidal\":%d,\"holds\":%d}",
                 i ? "," : "", i, p.name.c_str(), p.given.c_str(), p.center.x, p.center.y, p.orbitVel.x, p.orbitVel.y,
                 p.baseRadius, p.discovered ? 1 : 0, p.visited ? 1 : 0,
                 p.isSun ? 1 : 0, p.gravity, p.orbitParent, p.orbitRadius, p.atmosphereOuterRadius(), p.noiseIntensity,
                 o.radius, o.low, p.isSun ? 0.0f : p.maxSurfaceRadius(), o.tidal ? 1 : 0, o.holds);
        bodies += buf;
    }
    bodies += "]";
    char head[1024];
    snprintf(head, sizeof(head),
             "{\"x\":%.1f,\"y\":%.1f,\"vx\":%.3f,\"vy\":%.3f,\"rot\":%.1f,\"state\":%d,\"dominant\":%d,"
             "\"scale\":%.5f,\"walking\":%d,\"ax\":%.1f,\"ay\":%.1f,\"encounter\":%d,\"encDist\":%.0f,"
             "\"cow0x\":%.1f,\"cow0y\":%.1f,\"fx\":%.1f,\"fy\":%.1f,\"avx\":%.3f,\"avy\":%.3f,"
             "\"grounded\":%d,\"mx\":%.1f,\"my\":%.1f,\"cwx\":%.1f,\"cwy\":%.1f,\"lex\":%.1f,\"ley\":%.1f,"
             "\"hover\":%d,\"laser\":%d,\"rotv\":%.2f,\"floorGap\":%.1f,\"belowLine\":%.1f,"
             "\"dirt\":%d,\"building\":%d,\"buildOk\":%d,\"bx\":%.1f,\"by\":%.1f,\"why\":\"%s\",\"overGround\":%.1f,"
             "\"sealed\":%d,\"leak\":%d,\"leakx\":%.1f,\"leaky\":%.1f,\"leakGap\":%.1f,\"suit\":%.4f,\"bodies\":",
             app.lander.pos.x, app.lander.pos.y, app.lander.vel.x, app.lander.vel.y, app.lander.rotation,
             (int)app.state, app.dominantIdx, app.view.scale, (int)app.spacewalking,
             app.astronaut.pos.x, app.astronaut.pos.y, app.encounter.body, app.encounter.distance,
             app.cows.empty() ? 0.0f : app.cows[0].pos.x, app.cows.empty() ? 0.0f : app.cows[0].pos.y,
             app.view.focusX, app.view.focusY, app.astronaut.vel.x, app.astronaut.vel.y,
             (int)app.astronaut.grounded, Input::getMouseX(), Input::getMouseY(),
             screenToWorld(Input::getMouseX(), Input::getMouseY()).x,
             screenToWorld(Input::getMouseX(), Input::getMouseY()).y,
             app.laserEnd.x, app.laserEnd.y, app.hoverTarget, (int)app.laserOn, app.view.rotation,
             dbgFloorGap(), dbgBelowLine(),
             app.dirt, (int)app.building, (int)app.buildOk, app.buildAt.x, app.buildAt.y, app.buildWhy,
             app.spacewalking ? -dominantPlanet().terrainAt(app.astronaut.pos) : 0.0f,
             (int)app.sealed, (int)app.leak, dominantPlanet().center.x + app.leakAt.x,
             dominantPlanet().center.y + app.leakAt.y, app.leakGap, app.suit);
    // Harvestables within laser range of the astronaut, with where they are on
    // screen (canvas pixels) — lets a test aim at them.
    std::string items = ",\"flora\":[";
    {
        const Flora::Kit& k = dominantPlanet().flora;
        for (int i = 0; i < k.count; i++) {
            const Flora::Species& sp = k.species[i];
            char buf[128];
            snprintf(buf, sizeof(buf), "%s{\"family\":%d,\"leaf\":%d,\"tip\":%d,\"tall\":%d,\"min\":%.0f,\"max\":%.0f}",
                     i ? "," : "", (int)sp.family, (int)sp.leaf, (int)sp.tip, (int)sp.tall, sp.sizeMin, sp.sizeMax);
            items += buf;
        }
    }
    items += "],\"items\":[";
    if (app.spacewalking) {
        const Planet& p = dominantPlanet();
        NearField::Frame f = nearFrame(0.0f);
        Mat3 vm = app.view.matrix(app.width, app.height);
        bool first = true;
        for (int i = 0; i < (int)p.harvest.size(); i++) {
            const Planet::Harvestable& h = p.harvest[i];
            float rel = std::fmod(h.angle - f.viewAngle + 540.0f, 360.0f) - 180.0f;
            if (fabsf(rel) > f.halfSpanDeg) continue;
            Vec2 c = NearField::center(p, h);
            if (dist(c.x, c.y, app.astronaut.pos.x, app.astronaut.pos.y) > LASER_RANGE) continue;
            Vec2 clip = vm.transform(c);
            char buf[160];
            snprintf(buf, sizeof(buf),
                     "%s{\"i\":%d,\"x\":%.0f,\"y\":%.0f,\"kind\":%d,\"species\":%d,\"size\":%.0f,\"depth\":%.0f,\"alive\":%d}",
                     first ? "" : ",", i, (clip.x * 0.5f + 0.5f) * app.width,
                     (1.0f - (clip.y * 0.5f + 0.5f)) * app.height, (int)h.kind, (int)h.species, h.size, h.depth,
                     NearField::alive(h) ? 1 : 0);
            items += buf;
            first = false;
        }
    }
    items += "]";
    // The same for what grows in the caves, plus how much of each thing is
    // being carried.
    items += ",\"props\":[";
    if (app.spacewalking) {
        const Planet& p = dominantPlanet();
        Mat3 vm = app.view.matrix(app.width, app.height);
        bool first = true;
        for (int i = 0; i < (int)p.caveProps.size(); i++) {
            const Planet::CaveProp& q = p.caveProps[i];
            Vec2 c = CaveField::center(p, q);
            if (dist(c.x, c.y, app.astronaut.pos.x, app.astronaut.pos.y) > LASER_RANGE) continue;
            Vec2 clip = vm.transform(c);
            char buf[160];
            snprintf(buf, sizeof(buf), "%s{\"i\":%d,\"x\":%.0f,\"y\":%.0f,\"kind\":%d,\"alive\":%d,\"hp\":%.2f}",
                     first ? "" : ",", i, (clip.x * 0.5f + 0.5f) * app.width,
                     (1.0f - (clip.y * 0.5f + 0.5f)) * app.height, (int)q.kind,
                     CaveField::alive(q) ? 1 : 0, q.hp);
            items += buf;
            first = false;
        }
    }
    // ...and the ore uncovered near the player.
    items += "],\"ores\":[";
    if (app.spacewalking) {
        const Planet& p = dominantPlanet();
        Mat3 vm = app.view.matrix(app.width, app.height);
        bool first = true;
        for (int i = 0; i < (int)p.ores.size(); i++) {
            const Planet::Ore& o = p.ores[i];
            Vec2 c = Deposits::center(p, o);
            if (dist(c.x, c.y, app.astronaut.pos.x, app.astronaut.pos.y) > LASER_RANGE * 2.0f) continue;
            Vec2 clip = vm.transform(c);
            char buf[160];
            snprintf(buf, sizeof(buf), "%s{\"i\":%d,\"x\":%.0f,\"y\":%.0f,\"kind\":%d,\"mined\":%d,\"hp\":%.2f,\"heat\":%.2f}",
                     first ? "" : ",", i, (clip.x * 0.5f + 0.5f) * app.width,
                     (1.0f - (clip.y * 0.5f + 0.5f)) * app.height, (int)o.kind, o.mined ? 1 : 0, o.hp, o.heat);
            items += buf;
            first = false;
        }
    }
    {
        // Water: is this a wet world, how far the player is above (+) or
        // below (-) its level, and how deep in it they actually are.
        const Planet& p = dominantPlanet();
        Vec2 pp = playerPos();
        char buf[160];
        snprintf(buf, sizeof(buf), "],\"sea\":%d,\"seaAlt\":%.1f,\"wet\":%.1f,\"overWater\":%d",
                 p.sea ? 1 : 0, dist(pp.x, pp.y, p.center.x, p.center.y) - p.seaRadius(),
                 p.waterDepth(pp), p.overWater(atan2d(pp.y - p.center.y, pp.x - p.center.x)) ? 1 : 0);
        items += buf;
    }
    items += ",\"hoverProp\":" + std::to_string(app.hoverProp) + ",\"hoverOre\":" + std::to_string(app.hoverOre) +
             ",\"burnOre\":" + std::to_string(app.burnOre) +
             ",\"tool\":" + std::to_string(app.toolMode) + ",\"cutHeat\":" + std::to_string(app.cutHeat) +
             ",\"beamPress\":" + std::to_string(app.beamPress) + ",\"digging\":" + std::to_string((int)app.laserCutting) +
             ",\"laserOre\":" + std::to_string(app.laserOre) +
             ",\"cutOverheat\":" + std::to_string((int)app.cutOverheat) + ",\"inv\":[";
    for (int i = 0; i < App::ITEM_COUNT; i++) items += (i ? "," : "") + std::to_string(app.pack[i]);
    items += "],\"hold\":[";
    for (int i = 0; i < App::ITEM_COUNT; i++) items += (i ? "," : "") + std::to_string(app.hold[i]);
    items += "]";
    // Trading: the money, the upgrade levels, which post is in reach / open,
    // and every post of the world you are at — how far along the ground it
    // is (+ = right) and where its stall is on screen.
    items += ",\"suit\":" + std::to_string(app.suit) + ",\"hits\":" + std::to_string(app.hits) + ",\"flags\":" + std::to_string(app.flags) +
             ",\"everHeld\":" + std::to_string(app.everHeld) + ",\"warp\":" + std::to_string(app.warp) +
             ",\"jumps\":" + std::to_string(app.jumps) + ",\"seed\":" + std::to_string(app.system.seed) +
             ",\"jumpTime\":" + std::to_string(app.jumpTime) + ",\"jumpTarget\":" + std::to_string(app.jumpTarget) +
             ",\"nameOffer\":" + std::to_string(app.nameOffer) + ",\"flares\":" + std::to_string(app.pack[Items::FLARE]) +
             ",\"placing\":" + std::to_string((int)app.placing) + ",\"inRoom\":" + std::to_string(app.inRoom) +
             ",\"ghostOk\":" + std::to_string((int)(app.ghostOn && app.ghostOk)) + ",\"rooms\":" + roomsDump() +
             ",\"fuel\":" + std::to_string(app.lander.fuel) + ",\"maxFuel\":" + std::to_string(maxFuel()) +
             ",\"broken\":" + std::to_string(app.broken) + ",\"crashT\":" + std::to_string(gCrashT) + ",\"refining\":" + std::to_string((int)app.refining) + ",\"gift\":" + std::to_string(gGiftT) + ",\"giftPending\":" + std::to_string((int)gGiftPending) +
             ",\"thrust\":" + std::to_string(app.lander.thrusting) +
             ",\"auto\":{\"body\":" + std::to_string(app.autoBody) + ",\"hold\":" + std::to_string((int)app.autoHold) +
             ",\"rest\":" + std::to_string((int)app.autoRest) + ",\"burn\":" + std::to_string((int)app.autoBurn) +
             ",\"sense\":" + std::to_string(app.autoSense) + ",\"spent\":" + std::to_string(app.autoSpent) +
             ",\"at\":" + std::to_string(app.autoTrace[0]) + ",\"trackR\":" + std::to_string(app.autoTrace[1]) +
             ",\"trackOut\":" + std::to_string(app.autoTrace[2]) + ",\"trackRound\":" + std::to_string(app.autoTrace[3]) +
             ",\"off\":" + std::to_string(app.autoTrace[4]) + "}" +
             ",\"title\":" + std::to_string(app.titleOpen ? 1 : 0) + ",\"stuck\":" + std::to_string(app.stuckIdx) +
             ",\"scan\":" + std::to_string((int)app.scanMarks.size()) + ",\"online\":" +
             std::to_string(app.online ? 1 : 0) + ",\"netId\":" + std::to_string(app.netId) + ",\"clock\":" +
             std::to_string(app.worldFrames) + ",\"lastPost\":[" +
             std::to_string(app.lastPostPlanet) + "," + std::to_string(app.lastPostIdx) + "]";
    // Chests and charms: the chests within a few hundred units (where each
    // is on screen, whether it is open, whether it holds a charm for you),
    // the one in reach, the lid being opened, and the charms owned and worn.
    items += ",\"chests\":[";
    {
        const Planet& p = dominantPlanet();
        Mat3 vm = app.view.matrix(app.width, app.height);
        bool first = true;
        for (int i = 0; i < (int)p.chests.size(); i++) {
            const Planet::Chest& c = p.chests[i];
            Vec2 w = p.center + c.local + Vec2(cosd(c.dir), sind(c.dir)) * (10.0f - NearField::WALK_DROP);
            if (dist(w.x, w.y, app.astronaut.pos.x, app.astronaut.pos.y) > 700.0f) continue;
            Vec2 clip = vm.transform(w);
            char buf[160];
            snprintf(buf, sizeof(buf), "%s{\"i\":%d,\"x\":%.0f,\"y\":%.0f,\"open\":%d,\"charm\":%d,\"depth\":%.0f}",
                     first ? "" : ",", i, (clip.x * 0.5f + 0.5f) * app.width, (1.0f - (clip.y * 0.5f + 0.5f)) * app.height,
                     chestOpened(app.dominantIdx, i) ? 1 : 0, chestLoot(app.dominantIdx, i).charm, c.depth);
            items += buf;
            first = false;
        }
    }
    items += "],\"nearChest\":" + std::to_string(app.nearChest) + ",\"chestT\":" + std::to_string(app.chestFx.t) +
             ",\"chestsEver\":" + std::to_string(app.chestsEver) + ",\"chestCount\":" +
             std::to_string(dominantPlanet().chests.size()) + ",\"caveRooms\":" +
             std::to_string(dominantPlanet().caveRooms.size()) + ",\"depth\":" +
             std::to_string((int)(dominantPlanet().surfaceRadius(atan2d(app.astronaut.pos.y - dominantPlanet().center.y,
                                                                          app.astronaut.pos.x - dominantPlanet().center.x)) -
                                  dist(app.astronaut.pos.x, app.astronaut.pos.y, dominantPlanet().center.x, dominantPlanet().center.y))) +
             ",\"airJumps\":" + std::to_string(app.airJumps) +
             ",\"charms\":{\"own\":" + std::to_string(app.charmsOwned) + ",\"on\":[";
    for (int s = 0; s < Charm::SLOTS; s++) items += (s ? "," : "") + std::to_string(app.charmSlot[s]);
    items += "]}";
    // Night crawlers: where each is on screen (canvas pixels, as drawn), its
    // state (Crawler::State) and hits left, how high the sun is where you
    // stand, and the sword's clock.
    items += ",\"crawlers\":[";
    {
        const Planet& p = dominantPlanet();
        Mat3 vm = app.view.matrix(app.width, app.height);
        bool first = true;
        for (const Crawler& c : app.crawlers) {
            Vec2 w = p.center + c.bodyCenter() - c.local.normalize() * NearField::WALK_DROP;
            Vec2 clip = vm.transform(w);
            char buf[160];
            snprintf(buf, sizeof(buf), "%s{\"x\":%.0f,\"y\":%.0f,\"state\":%d,\"hp\":%d}", first ? "" : ",",
                     (clip.x * 0.5f + 0.5f) * app.width, (1.0f - (clip.y * 0.5f + 0.5f)) * app.height,
                     (int)c.state, c.hp);
            items += buf;
            first = false;
        }
    }
    items += "],\"bats\":[";
    {
        const Planet& p = dominantPlanet();
        Mat3 vm = app.view.matrix(app.width, app.height);
        bool first = true;
        for (const Bat& b : app.bats) {
            Vec2 w = p.center + b.local - b.local.normalize() * NearField::WALK_DROP;
            Vec2 clip = vm.transform(w);
            char buf[160];
            snprintf(buf, sizeof(buf), "%s{\"x\":%.0f,\"y\":%.0f,\"state\":%d,\"roost\":%d}", first ? "" : ",",
                     (clip.x * 0.5f + 0.5f) * app.width, (1.0f - (clip.y * 0.5f + 0.5f)) * app.height,
                     (int)b.state, b.roostId);
            items += buf;
            first = false;
        }
    }
    items += "],\"serpents\":[";
    {
        const Planet& p = dominantPlanet();
        Mat3 vm = app.view.matrix(app.width, app.height);
        bool first = true;
        for (const Serpent& q : app.serpents) {
            Vec2 clip = vm.transform(p.center + q.local - q.local.normalize() * NearField::WALK_DROP);
            char buf[128];
            snprintf(buf, sizeof(buf), "%s{\"x\":%.0f,\"y\":%.0f,\"state\":%d,\"hp\":%d,\"away\":%.0f,\"speed\":%.2f}",
                     first ? "" : ",", (clip.x * 0.5f + 0.5f) * app.width, (1.0f - (clip.y * 0.5f + 0.5f)) * app.height,
                     (int)q.state, q.hp, (p.center + q.local - app.astronaut.pos).length(), q.vel.length());
            items += buf;
            first = false;
        }
    }
    // The others' creatures (Net::foes) at this world: on screen as drawn,
    // kind (Net::FoeKind), state, hits left, owner, gone from their list.
    items += "],\"foes\":[";
    {
        const Planet& p = dominantPlanet();
        Mat3 vm = app.view.matrix(app.width, app.height);
        bool first = true;
        for (const Net::Foe& f : Net::foes) {
            if (f.planet != app.dominantIdx) continue;
            Vec2 c = f.kind == Net::CRAWLER ? f.c.bodyCenter() : f.pos();
            Vec2 clip = vm.transform(p.center + c - c.normalize() * NearField::WALK_DROP);
            int hp = f.kind == Net::CRAWLER ? f.c.hp : f.kind == Net::BAT ? f.b.hp : f.s.hp;
            char buf[192];
            Vec2 me = app.astronaut.pos - p.center;
            float d = (me + me.normalize() * Astronaut::BODY_UP - c).length();
            snprintf(buf, sizeof(buf), "%s{\"x\":%.0f,\"y\":%.0f,\"kind\":%d,\"state\":%d,\"hp\":%d,\"owner\":%d,\"orphan\":%d,\"d\":%.1f}",
                     first ? "" : ",", (clip.x * 0.5f + 0.5f) * app.width, (1.0f - (clip.y * 0.5f + 0.5f)) * app.height,
                     f.kind, f.state(), hp, f.owner, f.orphan ? 1 : 0, d);
            items += buf;
            first = false;
        }
    }
    items += "],\"peers\":" + std::to_string((int)Net::peers.size());
    {
        float slide = 0.0f;     // how far into their slide the other players are, at most (Net: d[36])
        for (const Net::Peer& q : Net::peers) slide = std::max(slide, q.walker.slidePose);
        items += ",\"peerSlide\":" + std::to_string(slide);
    }
    items += ",\"inWater\":" + std::to_string(app.astronaut.wet) + ",\"inHole\":" + std::to_string(app.inHole) +
             ",\"hitStop\":" + std::to_string(app.hitStop) +
             ",\"fall\":[" + std::to_string(app.lastLanding) + "," + std::to_string(app.lastFall) + "]" +
             ",\"sway\":[" + std::to_string(app.swayClock) + "," + std::to_string(app.swayRate) + "]" +
             ",\"weather\":[" + std::to_string(app.wxFall) + "," + std::to_string(app.wxSnow) + "," +
             std::to_string(app.wxDrawn) + "]" +
             ",\"fish\":[" + std::to_string(app.fishSeen) + "," + std::to_string(app.fishAir) + "," +
             std::to_string(app.fishNear) + "]";
    items += ",\"night\":" + std::to_string(app.nightShown);
    // What you lost where you died ([world, x, y (from its center), how much]),
    // the ship growing you (seconds in, -1 = not), and a ship that blew up.
    items += ",\"lost\":[";
    for (size_t k = 0; k < gLost.size(); k++) {
        char buf[96];
        snprintf(buf, sizeof(buf), "%s[%d,%.1f,%.1f,%d]", k ? "," : "", gLost[k].planet, gLost[k].local.x, gLost[k].local.y, lostTotal(gLost[k]));
        items += buf;
    }
    items += "],\"regrow\":" + std::to_string(gRegrowT) + ",\"blown\":" + std::to_string(gShipBlown ? 1 : 0) +
             ",\"booms\":" + std::to_string(gBooms.size());
    items += ",\"sunHere\":" + std::to_string(sunHeight(dominantPlanet(), playerPos() - dominantPlanet().center)) +
             ",\"sword\":" + std::to_string(app.swordT) +
             ",\"swordAng\":" + std::to_string(app.astronaut.swordAng) +
             ",\"swordPoint\":" + std::to_string(app.astronaut.swordPoint) +
             ",\"facing\":" + std::to_string(app.astronaut.facing) +
             ",\"walkAnim\":" + std::to_string(app.astronaut.walkAnim);
    // The exhaust: is the fluid live, and what it has cost (ms stepping, ms
    // drawing, over how many frames; reading it starts the count again).
    items += ",\"plume\":[" + std::to_string(app.plume.live() ? 1 : 0) + "," + std::to_string(app.plumeMs[0]) + "," +
             std::to_string(app.plumeMs[1]) + "," + std::to_string(app.plumeMs[2]) + "]";
    app.plumeMs[0] = app.plumeMs[1] = app.plumeMs[2] = 0.0;
    items += ",\"credits\":" + std::to_string(app.credits) + ",\"cargo\":" + std::to_string(app.cargo) +
             ",\"nearPost\":" + std::to_string(app.nearPost) + ",\"tradePost\":" + std::to_string(app.tradePost) +
             ",\"upgrades\":[";
    for (int i = 0; i < Trade::UPGRADES; i++) items += (i ? "," : "") + std::to_string(app.upgrades[i]);
    items += "],\"posts\":[";
    {
        const Planet& p = dominantPlanet();
        Mat3 vm = app.view.matrix(app.width, app.height);
        Vec2 pp = playerPos();
        float pa = atan2d(pp.y - p.center.y, pp.x - p.center.x);
        for (int i = 0; i < (int)p.outposts.size(); i++) {
            const Planet::Outpost& o = p.outposts[i];
            Vec2 clip = vm.transform(Outposts::ground(p, o));
            char buf[256];
            snprintf(buf, sizeof(buf), "%s{\"i\":%d,\"angle\":%.3f,\"along\":%.0f,\"x\":%.0f,\"y\":%.0f,\"keeper\":\"%s\",\"folk\":%d,\"closed\":%d}",
                     i ? "," : "", i, o.angle,
                     (std::fmod(o.angle - pa + 540.0f, 360.0f) - 180.0f) * p.baseRadius * DEG2RAD,
                     (clip.x * 0.5f + 0.5f) * app.width, (1.0f - (clip.y * 0.5f + 0.5f)) * app.height,
                     o.keeper.c_str(), (int)o.folk.size(), o.closed ? 1 : 0);
            items += buf;
        }
    }
    items += "]" + infestDump();
    std::string json = std::string(head) + bodies + items + "}";
    EM_ASM({ window.GAME_DUMP = JSON.parse(UTF8ToString($0)); }, json.c_str());
}

// Chart a world the first time the player gets close to it.
static void updateDiscovery() {
    Vec2 sp = playerPos();
    for (Planet& p : app.planets) {
        if (p.discovered || p.isSun) continue;
        float reach = p.baseRadius * 2.5f + 6000.0f;
        if (dist(sp.x, sp.y, p.center.x, p.center.y) > reach) continue;
        p.discovered = true;
        // The locals pay for your survey (decision 9).
        addCredits(50);
        int idx = (int)(&p - &app.planets[0]);
        // The last world of the system charted: the star may be named now
        // (N, once this world has its name, or from anywhere in open space).
        bool last = allCharted() && app.planets[app.sunIdx].given.empty();
        std::string more = last ? "  \xc2\xb7  every world charted: the star can be named" : "";
        if (p.given.empty()) {
            showEvent("Discovered " + p.name, p.kind + "  \xc2\xb7  50 credits  \xc2\xb7  N to name it" + more);
            offerName(idx);
        } else {
            // Somebody got here first and named it.
            showEvent("Discovered " + p.given, kindLine(p) + "  \xc2\xb7  named by " +
                      (p.givenBy.empty() ? std::string("another visitor") : p.givenBy) + more);
            if (last) offerName(app.sunIdx);
        }
        saveGame();
    }
}

// Out past the last world there is nothing to fly to: another star is a jump
// away, never a flight. Say so each time the ship goes out there, rather than
// let it drift on in silence until the tank is dry (and objective() points
// the way back until it has come in again).
static constexpr float BEYOND_OUT = 1.25f;          // x the system's reach: out of it...
static constexpr float BEYOND_IN = 1.12f;           // ...and back in
static void updateBeyond() {
    Vec2 sun = app.planets[app.sunIdx].center, at = playerPos();
    float out = dist(at.x, at.y, sun.x, sun.y) / systemReach();
    if (app.beyondSystem) {
        if (out < BEYOND_IN) app.beyondSystem = false;
        return;
    }
    if (out < BEYOND_OUT || app.state != PLAYING || app.titleOpen) return;
    app.beyondSystem = true;
    showEvent("Open space", app.upgrades[Trade::StarDrive] >= 1
                  ? "Nothing out here for light years. J opens the galaxy map: pick a star to jump to"
                  : "Nothing out here for light years. Only a star drive reaches another star: turn back");
}

// Push the "where am I" readout to the DOM HUD, only when it changes.
static void updateNavHud() {
    int total = 0, found = 0;
    for (const Planet& p : app.planets) {
        if (p.isSun) continue;
        total++;
        if (p.discovered) found++;
    }
    const Planet& b = dominantPlanet();
    int key = app.dominantIdx * 10000 + found * 10 + (b.discovered ? 1 : 0);
    if (key == app.navHudKey) return;
    app.navHudKey = key;
    EM_ASM({
        if (window.updateNav) window.updateNav(UTF8ToString($0), UTF8ToString($1),
                                               UTF8ToString($2), $3, $4, $5);
    }, b.discovered ? displayName(b).c_str() : "Uncharted world", b.discovered ? kindLine(b).c_str() : "",
       app.system.starName.c_str(), found, total, (int)app.system.seed);
}

// The HUD's pointer to the nearest trading post on the world you are at: how
// far along the ground, and which way (right = the way angles grow, with the
// camera rolled upright). Only near the ground, and only when it changes.
static void updateTraderHud() {
    const Planet& p = dominantPlanet();
    bool show = !p.isSun && !p.outposts.empty() && !app.mapMode &&
                (app.spacewalking || app.state != PLAYING || app.lander.altitude < 6000.0f);
    float along = 0.0f;
    int key = -1;
    bool closed = false;
    if (show) {
        int i = Outposts::nearest(p, playerPos(), &along);
        float d = fabsf(along);
        closed = i >= 0 && p.outposts[i].closed;
        // Steps of ten units close by, a hundred further off.
        int bucket = d < 1000.0f ? (int)(d / 10.0f) : 100 + (int)(d / 100.0f);
        key = (((app.dominantIdx * 8 + i) * 4096 + bucket) * 2 + (along > 0.0f ? 1 : 0)) * 2 + (closed ? 1 : 0);
    }
    if (key == app.traderHudKey) return;
    app.traderHudKey = key;
    EM_ASM({ if (window.setTraderHint) window.setTraderHint($0, $1, $2); }, along, show ? 1 : 0, closed ? 1 : 0);
}

static void mainLoop() {
    // Resize handling.
    int w, h;
    emscripten_get_canvas_element_size("#canvas", &w, &h);
    if (w != app.width || h != app.height) {
        app.width = w;
        app.height = h;
        glViewport(0, 0, w, h);
    }

    double now = emscripten_get_now() / 1000.0;
    float dt = (float)(now - app.lastFrameTime);
    app.lastFrameTime = now;
    if (dt > 0.05f) dt = 0.05f;        // clamp to avoid huge catch-up steps
    float timeScale = dt * 60.0f;       // 1 == one 60fps frame (original tuning)
    // The title screen holds the world still, and the keys do nothing.
    const bool live = !app.titleOpen;
    if (!live) { dt = 0.0f; timeScale = 0.0f; }
    // Online, the system's clock is the server's: this frame is however far
    // it has moved (a little more or less than the local frame when the two
    // drift), and a big gap (a tab left in the background) is jumped.
    bool clockJump = false;
    if (app.online && live) {
        double target = EM_ASM_DOUBLE({ return window.net ? window.net.clockMs() : 0; }) * 0.06;
        double diff = target - app.worldFrames;
        if (diff > 180.0 || diff < -180.0) {
            clockJump = true;
            app.worldFrames = target - timeScale;
        } else {
            timeScale = (float)std::clamp(diff, 0.0, 3.0);
            dt = timeScale / 60.0f;
        }
    }

    syncDebugFromJS();
    // The water-level knob moved: what has flooded was worked out for the old
    // level. Drop the dig window so it is rebuilt (and re-flooded) at the new.
    {
        static float lastWaterLevel = 0.0f;
        if (gDebug.waterLevel != lastWaterLevel) {
            lastWaterLevel = gDebug.waterLevel;
            for (Planet& p : app.planets) p.carve.release();
        }
    }

    // Edge-triggered keys: thrust (lift off from a landing) and R (restart).
    // (Not while the ship is growing you again: a couple of seconds.)
    const bool hands = live && !regrowing() && !gifting();
    bool thrustKey = hands && (Input::isKeyDown(Input::KEY_W) || Input::isKeyDown(Input::KEY_UP));
    bool restartKey = live && Input::isKeyDown(KEY_R);
    bool thrustPressed = thrustKey && !app.prevThrustKey;
    bool restartPressed = restartKey && !app.prevRestartKey;
    app.prevThrustKey = thrustKey;
    app.prevRestartKey = restartKey;

    // M — the maps (the page's window.maps: tabs for the world, the system
    // and the galaxy). It opens on the world you are on or over, else on the
    // system map (the camera frames every orbit; you keep flying); M again
    // shuts it. (Up, the page takes M itself; this is for the phone's Map
    // button too.)
    bool mapKey = live && Input::isKeyDown(KEY_M);
    if (mapKey && !app.prevMapKey) {
        EM_ASM({ if (window.maps) window.maps.toggle(); });
    }
    app.prevMapKey = mapKey;
    // The page's tabs follow the system map, which the game can end itself
    // (a new run, a rescue, a jump).
    {
        static int told = -1;
        if ((int)app.mapMode != told) {
            told = (int)app.mapMode;
            EM_ASM({ if (window.maps) window.maps.systemIs($0); }, told);
        }
    }

    // E — exit ship (when landed) or re-enter (when close enough on foot).
    bool exitKey     = hands && Input::isKeyDown(Input::KEY_E);
    bool exitPressed = exitKey && !app.prevExitKey;
    app.prevExitKey  = exitKey;

    if (exitPressed) {
        if (app.tradePost >= 0) {
            // Done trading.
            closeTrade();
        } else if (app.spacewalking && wouldTrade()) {
            // At a trader's stall: E is "talk to them" — by day.
            const Planet::Outpost& o = dominantPlanet().outposts[app.nearPost];
            if (o.closed) notice(o.keeper + " has shut up shop for the night. Posts on the day side are open");
            else openTrade(app.nearPost);
        } else if (app.spacewalking && app.nearChest >= 0) {
            // Beside a chest still shut: open it.
            openChest(app.nearChest);
        } else if (app.spacewalking && myRoomHere() >= 0 && !atShip()) {
            // In a room of yours: its store (the bag, with the store open to you).
            EM_ASM({ if (window.toggleInventory) window.toggleInventory(true); });
        } else if (app.spacewalking) {
            if (atShip()) {
                app.astronaut.active = false;
                app.spacewalking     = false;
                // Aboard: the pack goes in the hold (all but the carbon).
                storePack();
                saveGame();
            }
        } else if (app.state == LANDED && !crashing()) {
            const Planet& p = dominantPlanet();
            float ang   = atan2d(app.lander.pos.y - p.center.y,
                                 app.lander.pos.x - p.center.x);
            float surfR = p.visibleRadius(ang);     // out onto the ground, or into the water it floats on
            Vec2 spawnPos(p.center.x + cosd(ang) * (surfR + Astronaut::RADIUS + 2.0f),
                          p.center.y + sind(ang) * (surfR + Astronaut::RADIUS + 2.0f));
            app.astronaut.spawn(spawnPos);
            app.spacewalking = true;
        }
    }

    // Parked, the ship makes its own fuel. (F aboard, which used to, only
    // says so; on foot the same key makes air.)
    updateRefinery(dt);
    {
        bool fuelKey = hands && !app.spacewalking && Input::isKeyDown(KEY_F);
        if (!app.spacewalking) {
            if (fuelKey && !app.prevAirKey)
                notice(app.state == LANDED ? "The ship makes fuel by itself while it is parked, from the carbon you carry"
                                           : "The ship makes fuel from the carbon you carry once it is parked on the ground");
            app.prevAirKey = fuelKey;
        }
    }

    // Advance the solar system, then re-pick the body the ship answers to.
    // While landed/spacewalking the dominant body is frozen: you're ON it, and
    // letting it flip (e.g. tidal tug-of-war on a moon) would teleport the
    // stuck-to-surface ship.
    //
    // Tuning aid: the debug panel can pin the time of day (-5 = auto). The
    // world you're at (or its planet, if you're on a moon) is frozen on its
    // orbit at the angle that puts the star in the requested direction —
    // 270 = noon over the spawn point, ~350 = sunset there.
    // Warp (T): the ship runs ahead along its path, in open space (warpAhead).
    // Steering, air or coming up on a world stop it.
    {
        bool warpKey = live && Input::isKeyDown(KEY_T);
        if (warpKey && !app.prevWarpKey) {
            if (warpAllowed()) {
                app.warp = app.warp == 1 ? 4 : (app.warp == 4 ? 16 : 1);
                notice(app.warp == 1 ? "Warp off" : "Warp x" + std::to_string(app.warp) + ": running ahead along your path");
            } else if (app.autoBody >= 0 && app.state == PLAYING && !app.autoHold) {
                notice("No warp while the autopilot is making orbit: steer to take the ship back");
            } else {
                notice("Warp works only in open space: out of the air and well clear of every world");
            }
        }
        app.prevWarpKey = warpKey;
        // The autopilot (P), in flight. (Anywhere else it is off.)
        bool flying = app.state == PLAYING && app.lander.active && !app.spacewalking && app.jumpTime < 0.0f;
        bool autoKeyDown = hands && Input::isKeyDown(KEY_P);
        if (autoKeyDown && !app.prevAutoKey && flying) autoKey();
        app.prevAutoKey = autoKeyDown;
        if (!flying && app.autoBody >= 0) autoOff(nullptr);
        bool steer = steering() || app.autoBurn;
        if (app.warp > 1 && steer) {
            app.warp = 1;
        } else if (app.warp > 1 && !warpAllowed()) {
            app.warp = 1;
            if (app.state == PLAYING && app.lander.active && !app.spacewalking && app.jumpTime < 0.0f)
                notice("Warp off: coming up on " + displayName(dominantPlanet()));
        }
    }
    {
    // "The world you're at", for the pin, is the one whose ground is live
    // (updateActiveField): the one whose sky you last came within. It is NOT
    // the one that pulls hardest. That one changes hands out in open space, on
    // the way from world to world, and the pin went with it: the world ahead
    // leapt to the pinned place on its orbit, the ship was carried along with
    // it (1.3 million units in one frame, in a test), and the world behind
    // sprang back to where its orbit has it. Now the world you left stays
    // pinned for the whole flight, and the pin moves on only when you arrive
    // in the next one's sky. (The user, 2026-12-03, flying with Sun Angle
    // left at 177 in the debug panel: "it suddenly flips everything and
    // you're not even aimed at the right planet anymore", and "after a camera
    // rotation there was no planet behind me and it was on the other side".)
    const int atIdx = app.activeFieldIdx >= 0 && app.activeFieldIdx < (int)app.planets.size()
                          ? app.activeFieldIdx : app.dominantIdx;
    int pinIdx = -1;
    if (gDebug.sunOverride >= 0.0f) {
        pinIdx = atIdx;
        while (app.planets[pinIdx].orbitParent >= 0 &&
               !app.planets[app.planets[pinIdx].orbitParent].isSun)
            pinIdx = app.planets[pinIdx].orbitParent;
    }
    const Vec2 atVelBefore = app.planets[atIdx].orbitVel;
    app.worldFrames += timeScale;
    for (int i = 0; i < (int)app.planets.size(); i++) {
        Planet& p = app.planets[i];
        p.orbitPinned = (i == pinIdx);
        if (p.orbitPinned) p.orbitAngle = gDebug.sunOverride - 180.0f;
        p.advanceTo(app.planets, app.worldFrames);
    }
    // Engaging, moving or releasing the pin is not physics: the world you're
    // at jumps along its orbit and its velocity changes in a single frame.
    // Carry a flying ship (and the camera) through the same jump so the slider
    // can be used mid-flight; landed ships, the astronaut and the cows already
    // ride the body's orbitStep.
    bool pinEvent = pinIdx != app.prevPinIdx ||
                    (pinIdx >= 0 && gDebug.sunOverride != app.prevSunOverride) ||
                    clockJump;
    app.prevPinIdx = pinIdx;
    app.prevSunOverride = gDebug.sunOverride;
    if (pinEvent) {
        const Planet& at = app.planets[atIdx];
        // The part of this frame's move that was a teleport rather than motion.
        Vec2 jump = at.orbitStep - at.orbitVel * timeScale;
        app.view.focusX += jump.x;
        app.view.focusY += jump.y;
        if (app.state == PLAYING) {
            app.lander.pos += jump;
            app.lander.vel += at.orbitVel - atVelBefore;
        }
    }
    if (app.state == PLAYING && !app.spacewalking) {
        app.dominantIdx = dominantBody(app.lander.pos);
    }
    updateActiveField();

    // Everything standing on a world rides along with it. The cows live on the
    // home planet; carry them by its exact move this frame so their own
    // (ground-relative) motion is all that's left to simulate.
    for (Cow& cow : app.cows) {
        if (cow.state != Cow::State::Stowed) cow.pos += homePlanet().orbitStep;
    }

    switch (app.state) {
        case PLAYING:
            pollInput(timeScale);
            app.lander.update(app.planets, timeScale);
            updateContact();
            if (live) warpAhead(timeScale, dt);
            // Flying into the star ends the run.
            if (app.lander.active) {
                const Planet& sun = app.planets[app.sunIdx];
                if (dist(app.lander.pos.x, app.lander.pos.y, sun.center.x, sun.center.y) <
                    sun.baseRadius * 0.9f) {
                    app.lander.crash();
                    app.stuckIdx = app.sunIdx;
                    app.lander.landingOffset = app.lander.pos - sun.center;
                    app.state = CRASHED;
                    onCrashed();
                }
            }
            // Adrift with an empty tank: R calls for a rescue (the cargo is lost).
            if (restartPressed && app.lander.active && app.lander.fuel <= 0.0f) {
                rescue();
                break;
            }
            app.lander.updateBeam(dominantPlanet());
            runBeamGrab();
            updateCows(timeScale);
            break;
        case LANDED: {
            // Stick to the body so the ship rides its orbit while parked, and
            // share its velocity (the camera's follow prediction and the HUD
            // speed both read it).
            const Planet& body = app.planets[app.stuckIdx];
            app.lander.settle(body, timeScale);
            app.lander.pos = body.center + app.lander.landingOffset;
            app.lander.vel = body.orbitVel;
            // A new game's ship, still falling (see "The ship comes down broken").
            if (crashing()) updateCrash(body, timeScale);
            // Being brought to a post (tradeFetchShip): lowered out of the
            // sky, fast at first and slowing onto the ground, where the
            // legs take it up.
            if (app.fetchT > 0.0f) {
                Vec2 up = app.lander.landingOffset.normalize();
                app.fetchT -= timeScale / 60.0f;
                if (app.fetchT <= 0.0f) {
                    app.fetchT = 0.0f;
                    app.lander.vel = body.orbitVel - up * 1.6f;
                    app.lander.land(body);
                    app.lander.vel = body.orbitVel;
                    fetchLanded(body);
                } else {
                    float k = app.fetchT / FETCH_TIME;
                    app.lander.pos = app.lander.pos + up * (FETCH_HEIGHT * k * k);
                }
            }
            updateContact();                 // keep altitude readout fresh
            // Too little in the tank to get anywhere: R calls for a rescue.
            if (restartPressed && landedDry()) {
                rescue();
                break;
            }
            // (Off by default: fuel is made from carbon. The knob is kept for
            // trying the old pit-stop refill.)
            if (gDebug.refuelRate > 0.0f && app.lander.fuel < maxFuel()) {
                app.lander.fuel += gDebug.refuelRate * timeScale;
                if (app.lander.fuel > maxFuel()) app.lander.fuel = maxFuel();
            }
            // W lights the engine; held, it burns on the pad (big flames,
            // the hull trembling) for gDebug.liftDelay before the ship lets
            // go. Let go of W before then and the engine goes out. (A
            // broken one only coughs.)
            if (app.broken > 0 || crashing()) {
                app.lander.stopIgnition();
                if (thrustPressed && !app.spacewalking && !crashing()) engineDead();
            } else if (!app.spacewalking && (thrustPressed || (thrustKey && app.lander.ignition > 0.0f))) {
                if (app.lander.ignite(timeScale, gDebug.liftDelay * 60.0f)) {
                    app.lander.liftOff(body);
                    app.state = PLAYING;
                }
            } else {
                app.lander.stopIgnition();
            }
            // The herd keeps living while you are parked or out on foot: that
            // is when the ground can be cut out from under one.
            updateCows(timeScale);
            break;
        }
        case CRASHED: {
            // The wreck stays where it fell while the world moves on.
            const Planet& body = app.planets[app.stuckIdx];
            app.lander.pos = body.center + app.lander.landingOffset;
            app.lander.vel = body.orbitVel;
            if (restartPressed) rescue();
            break;
        }
    }
    }

    if (app.spacewalking) {
        // The astronaut simulates in the body's co-moving frame: carry them
        // with its orbital motion first, so their velocity stays relative to
        // the ground. Without this the planet slides out from under them at
        // orbital speed — far faster than they can walk — and ground friction
        // (which damps toward zero world velocity) makes catching up
        // impossible. orbitStep is the exact move updateOrbit just applied.
        app.astronaut.pos += dominantPlanet().orbitStep;
        // Keep the fine dig layer around the player BEFORE moving them: their
        // collision reads it.
        if (app.dominantIdx == app.activeFieldIdx && dominantPlanet().focusCarve(app.astronaut.pos))
            carveRefocused(dominantPlanet());
        // (Held still for the instant a sword hit freezes the fight.)
        if (app.hitStop <= 0.0f) {
            if (!gifting()) pollInputAstronaut(timeScale);
            else app.astronaut.jetting = false;
            // The trapdoors between stacked rooms open for you when you are
            // going up (a jump, the jetpack), holding down, or already
            // part-way through one; otherwise they are floor to stand on.
            climbLadder(timeScale);
            Planet::hatchesOpen = hatchWanted();
            Vec2 upWas = (app.astronaut.pos - dominantPlanet().center).normalize();
            float downWas = -app.astronaut.vel.dot(upWas);      // (for a landing the rock did not see: takeFall)
            app.astronaut.update(dominantPlanet(), timeScale);
            Planet::hatchesOpen = false;
            keepOnFloors();
            pullFree(dt);
            takeFall(dt, downWas);
            slideDust(timeScale);
        }

        // The item bar: 1 and 2 take the beam and the blade, 3 throws a
        // flare, 4 scans, 5 takes a module (so does a press on a slot). Q
        // swaps the beam and the blade.
        bool toolKey = hands && Input::isKeyDown(Input::KEY_Q);
        if (toolKey && !app.prevToolKey && hasBlade()) { app.toolMode = (app.toolMode + 1) % BAR_HELD; app.placing = false; app.building = false; }
        app.prevToolKey = toolKey;
        for (int k = 0; k < BAR_SLOTS; k++) {
            bool down = hands && Input::isKeyDown(KEY_1 + k);
            if (down && !app.prevBarKey[k]) barUse(k);
            app.prevBarKey[k] = down;
        }
        // F breathes carbon into the suit (so does a press on the suit bar).
        bool airKey = hands && Input::isKeyDown(KEY_F);
        if (airKey && !app.prevAirKey) useCarbon();
        app.prevAirKey = airKey;
        // The keys these had before the bar did: C scans, G throws a flare.
        bool scanKey = hands && Input::isKeyDown(KEY_C);
        if (scanKey && !app.prevScanKey) barUse(BAR_SCAN);
        app.prevScanKey = scanKey;
        bool flareKey = hands && Input::isKeyDown(KEY_G);
        if (flareKey && !app.prevFlareKey) barUse(BAR_FLARE);
        app.prevFlareKey = flareKey;
    } else if ((app.state == LANDED || (app.state == PLAYING && app.lander.altitude < 1500.0f)) &&
               app.dominantIdx == app.activeFieldIdx && dominantPlanet().hasDigs()) {
        // Parked, or flying low: show the caves and whatever has been dug
        // around the ship (the fine layer only covers ~3000 units around it).
        if (dominantPlanet().focusCarve(app.lander.pos)) carveRefocused(dominantPlanet());
    }

    // The locals go about their day, and look up when you come by. Is a
    // trader in reach? (Walking off, or boarding the ship, ends a trade.)
    {
        Planet& dp = dominantPlanet();
        Outposts::update(dp, dt, playerPos(), app.spacewalking, (sunWorldPos() - dp.center).normalize());
        app.nearPost = app.spacewalking ? Outposts::inReach(dp, app.astronaut.pos) : -1;
        if (app.tradePost >= 0 && app.nearPost != app.tradePost) closeTrade();
        // Night falls on a post while you trade: the trader packs up.
        if (app.tradePost >= 0 && app.tradePost < (int)dp.outposts.size() && dp.outposts[app.tradePost].closed) {
            std::string keeper = dp.outposts[app.tradePost].keeper;
            closeTrade();
            notice(keeper + " is shutting up for the night");
        }
        if (app.nearPost >= 0) app.flags |= App::F_POST;
        // The first time you come up to a stall that is open, its trader
        // talks to you (the user, 2026-12-05: "When you go to the village let
        // the villagers talk to you and explain everything on your first
        // time"): the panel opens as the small chat it always starts as, a
        // welcome and the choices, and each tab is explained the first time
        // you open it (shell.html renderGreeting, tabTalk). Once each time you
        // come into reach, until they have had their say (a choice picked).
        static int calledFrom = -1;
        if (app.nearPost < 0) calledFrom = -1;
        else if (calledFrom != app.nearPost && !(app.flags & App::F_TALKED) && app.tradePost < 0 && wouldTrade() &&
                 !dp.outposts[app.nearPost].closed && !app.titleOpen && !gWorldMapOpen) {
            calledFrom = app.nearPost;
            Input::releaseAll();
            openTrade(app.nearPost);
        }
        // What E does here, for the page: its hint ("Trade with Zuvi"), and
        // for a phone's Use button, which is only there when E would do
        // something, the word for it and who with ("Trade", "Zuvi"; "Board").
        // (A shut stall has the hint and no button: E there only says so.)
        std::string prompt, verb, who;
        if (gifting()) {
            // (The blade, given: E only goes on.)
        } else if (app.tradePost < 0 && wouldTrade()) {
            const Planet::Outpost& o = dp.outposts[app.nearPost];
            if (o.closed) prompt = "Closed for the night: opens at dawn";
            else { prompt = "Trade with " + o.keeper; verb = "Trade"; who = o.keeper; }
        } else if (app.tradePost < 0 && app.spacewalking && app.nearChest >= 0) {
            prompt = "Open the chest";
            verb = "Open";
        } else if (app.tradePost < 0 && app.spacewalking && atShip()) {
            verb = "Board";
        } else if (app.tradePost < 0 && myRoomHere() >= 0) {
            prompt = "Open your store";
            verb = "Open";
        }
        std::string told = prompt + "|" + verb + "|" + who;
        if (told != app.promptShown) {
            app.promptShown = told;
            EM_ASM({ if (window.setPrompt) window.setPrompt(UTF8ToString($0), UTF8ToString($1), UTF8ToString($2)); },
                   prompt.c_str(), verb.c_str(), who.c_str());
        }
    }

    // The other players: move them along, and catch up on cave formations
    // they mined before this world's caves were built here. (Telling them
    // where I am waits for the laser, below.)
    Net::update(timeScale, dt);
    if (app.online) Net::applyPending();

    // The suit, the scanner's clock, the herd, the jump.
    if (live) {
        app.playTime += dt;
        updateSuit(dt);
        app.scanTime = std::max(0.0f, app.scanTime - dt);
        app.scanCooldown = std::max(0.0f, app.scanCooldown - dt);
        updateHerd(dt);
        // J: the galaxy map (the jump is picked there: galaxyJump). N: name
        // the world just charted, or the one you are at.
        bool jumpKey = Input::isKeyDown(KEY_J);
        if (jumpKey && !app.prevJumpKey && app.jumpTime < 0.0f) EM_ASM({ if (window.maps) window.maps.galaxy(); else if (window.galaxy) window.galaxy.open(); });
        app.prevJumpKey = jumpKey;
        bool nameKey = Input::isKeyDown(KEY_N);
        if (nameKey && !app.prevNameKey) requestName();
        app.prevNameKey = nameKey;
        if (app.jumpTime >= 0.0f && app.jumpTime < 1e8f) {
            app.jumpTime += dt;
            if (app.jumpTime > 2.6f) finishJump();
        }
    }

    updateDiscovery();
    updateBeyond();
    updateZoom(timeScale);
    updateView(timeScale);
    updateShootingStar(dt);
    updateWind(dt);
    updateSway(dt);
    updateWeather(dt);

    // The beam, regrowth of what it took, and the bits it throws off. After
    // the camera: the cursor is turned into a world point through the view,
    // and the world moves ~60 units a frame along its orbit — aiming through
    // last frame's view would put the beam that far off target.
    // The blade first (a swing holds the laser off), then the night
    // crawlers and the bats, which it may have just cut.
    updateAimStick((float)(now - app.startTime) * 3.0f, live);
    updatePlacing();
    updateGift(dt);
    updateSword(dt, live);
    updateLaser(dt, (float)(now - app.startTime) * 3.0f);
    updateBuild(dt);
    updateGlobs(dt);
    updateEnemies(dt, timeScale, live);
    updateInfested(dt, live);
    updateChests(dt, live);
    // Where I am, to the others: after the laser, so the beam's end and the
    // arm's aim point are this frame's. Sent before it, they were last
    // frame's points against this frame's planet: off by a frame of orbit.
    Net::sendState(dt);
    NearField::update(dominantPlanet(), dt, app.laserTarget);
    CaveField::update(dominantPlanet(), dt, app.laserProp);
    Deposits::update(dominantPlanet(), dt, app.burnOre);
    updateWaterFx(dt, (float)(now - app.startTime) * 3.0f);
    updateParticles(dt, timeScale);
    {
        double t0 = emscripten_get_now();
        updatePlume(timeScale);
        if (app.plume.live()) { app.plumeMs[0] += emscripten_get_now() - t0; app.plumeMs[2] += 1.0; }
    }
    updateFlares(dt, timeScale);
    updateRooms(dt);
    updateSeal(dt);
    updateBooms(dt);
    updateBrokenShip(dt);
    updateRegrow(dt);
    updateExplored();
    updateLost();
    lostHint();
    for (App::Burn& b : app.burns) {
        if (b.heat > 0.0f) b.heat -= dt / 1.7f;       // cools in under two seconds
    }
    // Down a hole? (On the surface the astronaut's center is a couple of units
    // ABOVE the terrain line.) Eases, so the front ground thins and firms up
    // rather than popping.
    {
        float want = 0.0f;
        if (app.spacewalking) {
            const Planet& hp = dominantPlanet();
            Vec2 ap = app.astronaut.pos;
            float under = hp.surfaceRadius(atan2d(ap.y - hp.center.y, ap.x - hp.center.x)) -
                          dist(ap.x, ap.y, hp.center.x, hp.center.y);
            want = under > 6.0f ? 1.0f : 0.0f;
            // In a module whose floor is under the ground line at all, you
            // are in the ground: the front of it has to thin, or it is
            // drawn over you and over the module's foot. (Its floor is
            // level, so there is no bumpy ground to flicker on: any depth
            // counts. For a while a module that was not wholly buried was
            // made to count as the surface, which hid whoever was in one
            // that was half in the ground: the user, "I can't see myself in
            // my underground module".)
            if (app.inRoom >= 0 && app.inRoom < (int)hp.rooms.size()) want = under > 1.0f ? 1.0f : 0.0f;
        }
        float k = 0.14f * timeScale;
        app.inHole += (want - app.inHole) * (k > 1.0f ? 1.0f : k);
    }

    float shaderTime = (float)(now - app.startTime) * 3.0f;  // ~= original frameCount*0.05

    // Trajectory + heading arrow are space aids: only shown once the hull has
    // shrunk below ~legibility on screen, so they don't clutter the close view.
    bool flying = (app.state == PLAYING && app.lander.active);
    bool shipIsSmall = (24.0f * app.view.scale) < 22.0f;  // hull half-height in px
    bool spaceAids = flying && shipIsSmall;
    // The heading arrow only matters while maneuvering, so show it only while a
    // thrust/rotate key is held; the beacon + trajectory stay up regardless.
    bool steering = Input::isKeyDown(Input::KEY_W) || Input::isKeyDown(Input::KEY_UP) ||
                    Input::isKeyDown(Input::KEY_A) || Input::isKeyDown(Input::KEY_LEFT) ||
                    Input::isKeyDown(Input::KEY_D) || Input::isKeyDown(Input::KEY_RIGHT);

    // A ship blowing up shakes the view, for this frame's drawing only (the
    // camera's own follow never sees it).
    struct Shake {
        float dx = 0.0f, dy = 0.0f;
        ~Shake() { app.view.focusX -= dx; app.view.focusY -= dy; }
    } shake;
    if (float px = std::max(boomShake(), crashShake()); px > 0.0f) {
        shake.dx = (fxRand() - 0.5f) * 2.0f * px / std::max(app.view.scale, 1e-4f);
        shake.dy = (fxRand() - 0.5f) * 2.0f * px / std::max(app.view.scale, 1e-4f);
        app.view.focusX += shake.dx;
        app.view.focusY += shake.dy;
    }

    glStencilMask(0xFF);
    glClear(GL_COLOR_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    Mat3 viewMat = app.view.matrix(app.width, app.height);
    // Is there night in view? Then what is of the world is marked as it is
    // drawn (markWorld), for the dark that goes over it and not the sky.
    beginWorldMarks();

    // 1) Deep background: starfield.
    app.renderer.begin(viewMat, app.width, app.height);
    drawStars();
    app.renderer.end();

    // 1a) The sun: additive corona + core at its true world position, behind
    //     the planets so they occlude it when they pass in front.
    drawSun(viewMat);

    // 1b) Star occluders: black out the starfield behind the (translucent)
    //     mountain layers and behind the other worlds' discs, before the sky
    //     is laid over it.
    drawRidges(viewMat, true);
    drawSkyBodies(viewMat, true);

    // 1c) Sky band (atmosphere mode 0): the open sky above the terrain line.
    drawAtmospherePass(shaderTime, 0);

    // 1d) Distant ridge silhouettes, painted over the sky. Full unclipped
    //     bands — the terrain body drawn later occludes everything below the
    //     horizon, which is what makes them read as ranges BEYOND it. They
    //     also stamp the stencil, so the next group stays behind them.
    drawRidges(viewMat);

    // 1d1) Everything that lives BEHIND the mountains, clipped to where no
    //      ridge is: the system's other worlds and the star on the sky dome
    //      (they rise and set behind the ranges), the far hazy cloud band,
    //      and the occasional shooting star.
    beginBehindRidges();
    drawSkyBodies(viewMat);
    drawFarClouds(viewMat, shaderTime);
    drawShootingStar();
    endBehindRidges();

    // 1d2) Close up, the backdrop's screen-sized ranges and treelines in
    //      front of all that (and in place of the world's ranges).
    drawBackdrop();

    // 1e) Volumetric light shafts raking through the sky; the body (next) clips
    //     their lower ends so they read as landing on the ground.
    drawLightShafts(viewMat, shaderTime);

    // 1f) Under rain or snow, the sky and all of that goes grey.
    drawWeatherVeil(shaderTime, true);

    // 2) Planet bodies: SDF fill + material + slope lighting + crosshatch +
    //    day/night terminator, one fullscreen pass over every body (near
    //    planet from the live density field, far ones from silhouette rows).
    //    The water goes down first, behind the crust: it shows wherever the
    //    ground is lower than the sea.
    drawWaterPass(0, shaderTime);
    drawBodyPass();
    // ...and mark the cave's open space in the stencil, for the formations
    // that grow out of its walls (beginInCave).
    drawCaveMask();
    //    (From here on, what stands on the ground is marked for night's
    //    dark: markWorld. The ground the dark measures for itself, and the
    //    open water is left as the sky's own light on it.)
    markWorld(true);

    // 2a) Long cast shadows from peaks, darkening the valleys behind them.
    drawTerrainShadows(viewMat);

    // 2b) The paving round the trading posts, flat on the ground; then the
    //     ground shadows + cows, on top of the shaded body.
    app.renderer.begin(viewMat, app.width, app.height);
    Outposts::drawGround(app.renderer, dominantPlanet(), nearFrame(shaderTime));
    drawEntityShadows();
    for (const Cow& cow : app.cows) cow.draw(app.renderer, homePlanet());
    app.renderer.end();

    // 2c) Harvestable plants and minerals standing BEHIND the walking line
    //     (between it and the horizon edge), over the terrain.
    {
        NearField::Frame nf = nearFrame(shaderTime);
        app.renderer.begin(viewMat, app.width, app.height);
        NearField::draw(app.renderer, dominantPlanet(), nf, false, app.laserTarget);
        // The locals' trading posts stand on that strip too: hut, stall,
        // trader, the others out walking. The ship and the astronaut are
        // drawn later, so they pass in front.
        Outposts::draw(app.renderer, dominantPlanet(), nf, app.view.scale,
                       app.tradePost >= 0 ? app.tradePost : (wouldTrade() ? app.nearPost : -1));
        // ...and so do the nests of an infested world.
        if (infestOn()) Infestation::draw(app.renderer, dominantPlanet(), nf);
        // ...the ore uncovered in the rock, and what grows in the caves,
        // behind the walker. (Underground, these only show to someone who is
        // down there; the front-ground veil and their own fade see to that.)
        // The formations are clipped to the cave's open space, so the wall
        // hides their roots.
        CaveField::Frame cf = caveFrame(shaderTime);
        Deposits::draw(app.renderer, dominantPlanet(), cf, app.laserOre, app.burnOre);
        CaveField::draw(app.renderer, dominantPlanet(), cf, false, app.laserProp, CaveField::Part::Loose);
        app.renderer.end();
        beginInCave();
        app.renderer.begin(viewMat, app.width, app.height);
        CaveField::draw(app.renderer, dominantPlanet(), cf, false, app.laserProp, CaveField::Part::Walled);
        app.renderer.end();
        endInCave();
        // The caves' chests stand there too: over what grows by them (which
        // is all behind them: cave_gen.cpp), behind whoever comes for them.
        app.renderer.begin(viewMat, app.width, app.height);
        drawChests(shaderTime, false);
        app.renderer.end();
    }
    // 2d) The back wall of a space the player is sealed in (updateSeal),
    //     then the cement built by players, in front of all that (it stands
    //     on the walking line), behind the ship and the astronaut.
    drawSealWall(viewMat, shaderTime);
    drawBodyPass(BodyPass::Built);

    // 2d) Rain and snow, the part that falls behind the ship and the walker
    //     (the rest: 3c1b). (Not of the world, for night's dark: it is in
    //     the air, like the sky fill, the map and the exhaust that follow.)
    markWorld(false);
    drawWeather(viewMat, shaderTime, false);

    // 3) Face fill (atmosphere mode 1): from space, the sky sphere tints the
    //    planet face; near the surface it's gated to zero so the ground stays
    //    clear.
    drawAtmospherePass(shaderTime, 1);

    // 3b) Navigation overlay (orbit rings, world markers, name labels) once
    //     the view is far enough out that worlds are specks.
    drawNavOverlay(viewMat);

    // 3b+) The ship's exhaust: fire and smoke, behind the ships.
    {
        double t0 = emscripten_get_now();
        drawPlumePass();
        if (app.plume.live()) app.plumeMs[1] += emscripten_get_now() - t0;
    }

    // 3c) Ship + astronaut + space aids stay crisp on top of the sky.
    markWorld(true);
    app.renderer.begin(viewMat, app.width, app.height);
    if (spaceAids) drawTrajectory();
    // The rooms built here, behind whoever is in them.
    {
        Rooms::View rv;
        rv.focus = Vec2(app.view.focusX, app.view.focusY);
        rv.reach = 0.5f * sqrtf((float)app.width * app.width + (float)app.height * app.height) / app.view.scale * 1.1f;
        NearField::Frame nf = nearFrame(shaderTime);
        rv.light[0] = nf.light[0]; rv.light[1] = nf.light[1]; rv.light[2] = nf.light[2];
        rv.time = shaderTime;
        rv.below = app.inHole;
        rv.alpha = nf.strength;
        Rooms::draw(app.renderer, dominantPlanet(), rv, Rooms::Layer::Behind);
    }
    // The other players at this world: behind your own ship and you.
    Net::draw(app.renderer);
    app.lander.drawBeam(app.renderer);
    drawFetchBeam(app.renderer);
    if (gShipBlown && app.state == CRASHED) drawWreck(app.renderer, app.planets[app.stuckIdx], app.lander.pos, app.lander.livery);
    else app.lander.draw(app.renderer);
    drawFlares(shaderTime);
    // Night crawlers and cave bats, on the walking line: behind the astronaut.
    drawEnemies(shaderTime);
    // The fish, in the water with whoever is in it.
    drawFish(shaderTime, dt);
    // The astronaut after the ship: stepping out (and walking past it) they
    // are in front of it, never hidden behind the hull.
    if (app.spacewalking) app.astronaut.draw(app.renderer, dominantPlanet());
    // What a chest just opened held, rising out of it in its light.
    drawChests(shaderTime, true);
    // The faces of the rooms you are not in, over whoever is in them.
    {
        Rooms::View rv;
        rv.focus = Vec2(app.view.focusX, app.view.focusY);
        rv.reach = 0.5f * sqrtf((float)app.width * app.width + (float)app.height * app.height) / app.view.scale * 1.1f;
        NearField::Frame nf = nearFrame(shaderTime);
        rv.light[0] = nf.light[0]; rv.light[1] = nf.light[1]; rv.light[2] = nf.light[2];
        rv.time = shaderTime;
        rv.below = app.inHole;
        rv.alpha = nf.strength;
        Rooms::draw(app.renderer, dominantPlanet(), rv, Rooms::Layer::Front);
    }
    // A room in hand: where it would go.
    if (app.ghostOn) Rooms::drawGhost(app.renderer, dominantPlanet(), app.ghost, app.ghostOk, shaderTime);
    // Cave formations standing in front of the walking plane (the walled ones
    // clipped to the cave's open space, as behind).
    {
        CaveField::Frame cf = caveFrame(shaderTime);
        CaveField::draw(app.renderer, dominantPlanet(), cf, true, app.laserProp, CaveField::Part::Loose);
        app.renderer.end();
        beginInCave();
        app.renderer.begin(viewMat, app.width, app.height);
        CaveField::draw(app.renderer, dominantPlanet(), cf, true, app.laserProp, CaveField::Part::Walled);
        app.renderer.end();
        endInCave();
        app.renderer.begin(viewMat, app.width, app.height);
    }
    if (spaceAids || app.navAlpha > 0.5f) {
        // In space the ship is sub-pixel, so overlay a locator beacon on top of
        // it (also on the map while parked: it's the "you are here").
        drawShipBeacon();
        if (spaceAids && steering) drawHeadingArrow();
    }
    app.renderer.end();

    // 3c-) The water in front of the walking line: over the ship and the
    //      astronaut where they are in it, and standing in flooded holes.
    //      Before the veil, which is ground in front of that water.
    markWorld(false);
    drawWaterPass(1, shaderTime);

    // 3c0) Front-ground veil: the strip of ground in front of the walking line,
    //      drawn back over any hole that passes behind it — and over the
    //      astronaut while they are down there — see-through. After the
    //      player, before the plants that stand on that strip.
    drawBodyPass(BodyPass::Veil);
    //      ...and the water standing over that strip, where it is lake bed.
    drawWaterPass(2, shaderTime);
    markWorld(true);

    // 3c1) Harvestables IN FRONT of the walking line, over the ship and the
    //      astronaut — you walk behind the grass — then the beam, its
    //      sparks and the harvested bits on top of those.
    {
        NearField::Frame nf = nearFrame(shaderTime);
        app.renderer.begin(viewMat, app.width, app.height);
        NearField::draw(app.renderer, dominantPlanet(), nf, true, app.laserTarget);
        drawLaserFx(shaderTime);
        app.renderer.end();
    }
    markWorld(false);

    // 3c1a) The wind, over what stands on the ground.
    drawWind(viewMat, shaderTime);
    // 3c1b) Rain and snow in front of them.
    drawWeather(viewMat, shaderTime, true);

    // 3c2) Underground it is dark, and so is the land by night: all of it
    //      but what the lights reach (drawDark). The crawlers' eyes are
    //      lights themselves: over it.
    drawDark();
    drawNightEyes(shaderTime);
    drawNestGlow(shaderTime);
    // Lights that stand out of the dark: what you lost where you died, the
    // ship growing you again, a ship blowing up.
    app.renderer.begin(app.view.matrix(app.width, app.height), app.width, app.height);
    drawLost(app.renderer, shaderTime);
    drawWay(app.renderer, shaderTime);
    drawRegrow(app.renderer, shaderTime);
    drawBoomFx(app.renderer);
    app.renderer.end();

    // 3d) Near framing planes: dark silhouette bands (plus their spires and
    //     fronds) along the bottom of the frame, drawn after the ship because
    //     they are the closest depth plane. Screen-anchored, so they frame the
    //     scene without ever covering the player.
    drawForeground(shaderTime);
    // The scanner's marks are seen through everything, the near ground too.
    if (app.scanTime > 0.0f) {
        app.renderer.begin(viewMat, app.width, app.height);
        drawScan();
        app.renderer.end();
    }

    // 4) Clouds (alpha) in front of everything, incl. the ship (fly behind them).
    drawCloudsPass(shaderTime);

    // 5) Drifting dust motes (atmospheric volume), then the framing vignette —
    //    the topmost screen-space layers.
    drawWeatherVeil(shaderTime, false);      // the dull light under rain or snow
    drawMotes(shaderTime);
    drawWarpStreaks(viewMat, shaderTime);
    drawVignette();
    drawHurtFlash();

    // Push HUD state to the DOM overlay (defined in shell.html).
    EM_ASM({
        if (window.updateHUD) window.updateHUD($0, $1, $2, $3, $4, $5, $6, $7, $8);
    }, app.lander.fuel, maxFuel(), app.lander.altitude,
       // Speed relative to the world you're at — its own orbital motion is
       // tens of units a frame and would swamp the number you fly by.
       (app.lander.vel - dominantPlanet().orbitVel).length(),
       (int)app.state, app.cargo, maxCargo(), app.credits,
       (int)app.spacewalking);
    {
        // The suit, the pack and the hold, time warp, an empty tank.
        int hazard = 0;
        float rate = suitRate(&hazard);
        float left = rate > 1e-6f ? app.suit / rate : -1.0f;
        // (Dry: adrift with an empty tank, or parked on too little to lift off.)
        bool dry = (app.state == PLAYING && app.lander.active && app.lander.fuel <= 0.0f) || landedDry();
        EM_ASM({
            if (window.updateGame) window.updateGame($0, $1, $2, $3, $4, $5, $6, $7, $8, $9, $10, $11, $12, $13, $14);
        }, app.suit, left, hazard, (int)app.spacewalking, itemTotal(app.pack), packSize(), itemTotal(app.hold),
           holdSize(), app.cargo, maxCargo(), app.warp,
           app.astronaut.jetpackMax > 0.0f ? app.astronaut.jetpackFuel / app.astronaut.jetpackMax : 0.0f, (int)dry,
           haveItem(Trade::CARBON, true), app.pack[Trade::CARBON]);
        // Health: the hits left and the most there can be (told on a change).
        static int hitsTold = -1, maxTold = -1;
        if (app.hits != hitsTold || maxHits() != maxTold) {
            hitsTold = app.hits;
            maxTold = maxHits();
            EM_ASM({ if (window.setHits) window.setHits($0, $1); }, hitsTold, maxTold);
        }
        // The level and the way to the next (told on a change).
        static int xpTold = -1;
        if (app.xp != xpTold) {
            xpTold = app.xp;
            int l = playerLevel();
            EM_ASM({ if (window.setXp) window.setXp($0, $1, $2, $3); }, l, app.xp - xpFor(l),
                   l < MAX_LEVEL ? xpFor(l + 1) - xpFor(l) : 0, app.xp);
        }
        // The item bar: what is on it, the tool in hand, counts, levels, the
        // beam's heat (only told when something it shows has changed).
        std::string bar = barState();
        if (bar != app.barTold) {
            app.barTold = bar;
            EM_ASM({ if (window.updateBar) window.updateBar(UTF8ToString($0)); }, bar.c_str());
        }
        std::string obj = app.titleOpen ? std::string() : objective();
        if (obj != app.objectiveShown) {
            app.objectiveShown = obj;
            EM_ASM({ if (window.setObjective) window.setObjective(UTF8ToString($0), UTF8ToString($1)); }, obj.c_str(), gObjClip);
        }
        // The ship is broken (the landed line says why it will not lift
        // off): 2 or 1 as app.broken, 3 while it is still falling.
        static int brokenTold = -1;
        int broke = crashing() ? 3 : app.broken;
        if (broke != brokenTold) {
            brokenTold = broke;
            EM_ASM({ window.SHIP_BROKEN = $0; }, broke);
        }
    }
    wayHud();
    updateNavHud();
    updateTraderHud();
    updateNestHud();
    Net::pushLabels();
    if (app.creditsDirty) {
        app.creditsDirty = false;
        EM_ASM({ if (window.setCredits) window.setCredits($0); }, app.credits);
    }
    {
        static int lastAt = -1;
        int at = atShip() ? 1 : 0;
        if (at != lastAt) { lastAt = at; app.inventoryDirty = true; }
    }
    pushCharms();
    if (app.inventoryDirty) {
        app.inventoryDirty = false;
        // "pack counts | hold counts | pack size | hold size | at the ship |
        //  cows | this world's store counts | its size | in a room of mine"
        std::string counts;
        for (int i = 0; i < App::ITEM_COUNT; i++) counts += std::to_string(app.pack[i]) + ",";
        counts += "|";
        for (int i = 0; i < App::ITEM_COUNT; i++) counts += std::to_string(app.hold[i]) + ",";
        counts += "|" + std::to_string(packSize()) + "|" + std::to_string(holdSize()) + "|" +
                  std::to_string(atShip() ? 1 : 0) + "|" + std::to_string(app.cargo) + "|";
        for (int i = 0; i < Items::MATERIALS; i++) counts += std::to_string(storeOf(app.dominantIdx)[i]) + ",";
        counts += "|" + std::to_string(storeSize(app.dominantIdx)) + "|" + std::to_string(inMyRoom() ? 1 : 0);
        EM_ASM({ if (window.setInventory) window.setInventory(UTF8ToString($0)); }, counts.c_str());
    }
}

int main() {
    EmscriptenWebGLContextAttributes attrs;
    emscripten_webgl_init_context_attributes(&attrs);
    attrs.majorVersion = 2;
    attrs.minorVersion = 0;
    attrs.alpha = false;
    attrs.depth = false;
    attrs.stencil = true;    // "behind the mountains" clipping (see drawRidges)
    attrs.antialias = true;

    EMSCRIPTEN_WEBGL_CONTEXT_HANDLE ctx = emscripten_webgl_create_context("#canvas", &attrs);
    if (ctx <= 0) {
        printf("Failed to create WebGL 2 context!\n");
        return 1;
    }
    emscripten_webgl_make_context_current(ctx);

    emscripten_get_canvas_element_size("#canvas", &app.width, &app.height);
    glViewport(0, 0, app.width, app.height);

    init();
    emscripten_set_main_loop(mainLoop, 0, 1);
    return 0;
}
