#include "infestation.h"

#include <algorithm>
#include <cmath>

namespace {

unsigned int mix(unsigned int n) {
    n ^= n >> 16;
    n *= 0x7feb352du;
    n ^= n >> 15;
    n *= 0x846ca68bu;
    n ^= n >> 16;
    return n;
}
float h01(unsigned int n) { return (mix(n) & 0xffffffu) * (1.0f / 16777216.0f); }

struct Rng {
    unsigned int state;
    explicit Rng(unsigned int s) : state(s ? s : 1) {
        for (int i = 0; i < 3; i++) next01();
    }
    float next01() {
        state = state * 1664525u + 1013904223u;
        return (state >> 8) * (1.0f / 16777216.0f);
    }
    float range(float a, float b) { return a + next01() * (b - a); }
    int pick(int n) { int v = (int)(next01() * n); return v >= n ? n - 1 : v; }
    unsigned int nextSeed() {
        state = state * 1664525u + 1013904223u;
        return (state >> 4) | 1u;
    }
};

float wrapDeg(float a) { return std::fmod(a + 540.0f, 360.0f) - 180.0f; }
float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
float smooth(float e0, float e1, float x) {
    float t = clampf((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
float lerp(float a, float b, float t) { return a + (b - a) * t; }

// The share of the worlds it could have that it does.
const float SHARE = 0.30f;
// How many nests a world gets: this many, or one or two more.
const int NESTS_MIN = 3, NESTS_MORE = 3;
// A nest keeps this far from a trading post, and from the next nest.
const float FROM_POST = 1000.0f, FROM_NEST = 2500.0f;
// Seconds the sky takes to come all the way back, and a dead nest's roots
// to wither.
const float CLEAR_TIME = 9.0f, WITHER = 3.0f, COLLAPSE = 1.2f;
// How far behind the walking line a nest stands (with the posts' huts).
const float DEPTH = -14.0f;

// The sick sky: what the air scatters (green, where a clean sky scatters
// blue), its haze, its clouds, and the world's color seen from far off.
const float SICK_BETA[3] = {0.30f, 1.00f, 0.24f};      // x the clean sky's strongest
const float SICK_MIE[3] = {0.30f, 0.34f, 0.14f};
const float SICK_HAZE[3] = {0.66f, 0.78f, 0.40f};
const float SICK_CLOUD[3] = {0.84f, 0.93f, 0.62f};
const float SICK_CLOUD_DARK[3] = {0.27f, 0.39f, 0.25f};
const float SICK_SIG[3] = {0.44f, 0.80f, 0.28f};

// The nest's own tones: a dark plum (against the green of its sky), and the
// one accent, the light in its sacs.
const float FLESH[3] = {0.21f, 0.13f, 0.25f};
const float FLESH_LIT[3] = {0.33f, 0.21f, 0.35f};
const float FLESH_SHADE[3] = {0.12f, 0.08f, 0.16f};
const float INK[3] = {0.06f, 0.05f, 0.09f};
const float SAC[3] = {0.66f, 1.00f, 0.38f};
const float HUSK[3] = {0.33f, 0.31f, 0.30f};

void tint(Planet& p) {
    const PlanetLook& c = p.lookClean;
    float k = clampf(p.sick, 0.0f, 1.0f);
    float mx = std::fmax(c.skyBeta[0], std::fmax(c.skyBeta[1], c.skyBeta[2]));
    for (int i = 0; i < 3; i++) {
        p.look.skyBeta[i] = lerp(c.skyBeta[i], SICK_BETA[i] * mx, k);
        p.look.mieBeta[i] = lerp(c.mieBeta[i], SICK_MIE[i] * mx, k);
        p.look.haze[i] = lerp(c.haze[i], SICK_HAZE[i], k);
        p.look.cloudLit[i] = lerp(c.cloudLit[i], SICK_CLOUD[i], k);
        p.look.cloudDark[i] = lerp(c.cloudDark[i], SICK_CLOUD_DARK[i], k);
        p.look.sig[i] = lerp(c.sig[i], SICK_SIG[i], k * 0.8f);
    }
}

// Where the sky should be with `left` of the nests still alive: sick right
// through while they all stand, a little less so with each one cut out, and
// clean only when the last is gone.
float skyWith(const Planet& p, int left) {
    if (left <= 0 || p.nests.empty()) return 0.0f;
    return 0.55f + 0.45f * (float)left / (float)p.nests.size();
}

// A point on the ground strip, `along` from a nest at `depth`, and the angle
// it stands at.
Vec2 basePoint(const Planet& p, const Planet::Nest& n, float along, float depth, float* angle) {
    float a = n.angle + along / (p.baseRadius * DEG2RAD);
    float r = p.surfaceRadius(a) - NearField::groundDrop(depth);
    if (angle) *angle = a;
    return Vec2(p.center.x + cosd(a) * r, p.center.y + sind(a) * r);
}

}  // namespace

namespace Infestation {

unsigned int slots(unsigned int systemSeed, const int* kinds, int count, int homeSlot) {
    unsigned int mask = 0;
    auto could = [&](int i) { return i >= 0 && i < count && i != homeSlot && kinds[i] != 6; };
    for (int i = 0; i < count; i++)
        if (could(i) && h01(systemSeed * 0x9e3779b1u + (unsigned int)i * 0x85ebca6bu + 0x626c6974u) < SHARE)
            mask |= 1u << i;
    // Where everyone starts there is always one to find: the nearest world
    // it could have, the outer one first.
    if (systemSeed == 1u && !mask) {
        for (int d = 1; d < count && !mask; d++) {
            if (could(homeSlot + d)) mask |= 1u << (homeSlot + d);
            else if (could(homeSlot - d)) mask |= 1u << (homeSlot - d);
        }
    }
    return mask;
}

void take(Planet& p) {
    p.nests.clear();
    p.lookClean = p.look;
    p.infested = false;
    p.sick = 0.0f;
    if (p.isSun || !p.atmosphere || p.baseRadius < 1.0f) return;

    Rng rng(p.seed ^ 0x626c6974u);
    const float perDeg = p.baseRadius * DEG2RAD;
    // Dry, fairly level ground, clear of the mesas, the posts and the nests
    // already rooted.
    auto ok = [&](float a) {
        float lo = 1e30f, hi = -1e30f;
        for (float x = -120.0f; x <= 120.5f; x += 60.0f) {
            float aa = a + x / perDeg;
            float r = p.surfaceRadius(aa);
            if (p.sea && r < p.seaRadius() + 24.0f) return false;
            lo = std::fmin(lo, r);
            hi = std::fmax(hi, r);
        }
        if (hi - lo > 70.0f) return false;
        for (const Planet::Mesa& m : p.mesas)
            if (std::fabs(wrapDeg(a - m.angle)) * perDeg < m.half + 260.0f) return false;
        for (const Planet::Outpost& o : p.outposts)
            if (std::fabs(wrapDeg(a - o.angle)) * perDeg < FROM_POST) return false;
        for (const Planet::Nest& n : p.nests)
            if (std::fabs(wrapDeg(a - n.angle)) * perDeg < FROM_NEST) return false;
        return true;
    };
    int want = NESTS_MIN + rng.pick(NESTS_MORE);
    float start = rng.range(0.0f, 360.0f);
    for (int k = 0; k < want; k++) {
        float a0 = start + ((float)k + rng.range(-0.25f, 0.25f)) * 360.0f / (float)want;
        float size = rng.range(0.92f, 1.18f);
        unsigned int seed = rng.nextSeed();
        bool placed = false;
        for (int step = 0; step <= 60 && !placed; step++) {
            for (int side = -1; side <= 1 && !placed; side += 2) {
                if (step == 0 && side > 0) continue;
                float a = a0 + (float)(side * step) * 60.0f / perDeg;
                if (!ok(a)) continue;
                Planet::Nest n;
                n.angle = std::fmod(a + 720.0f, 360.0f);
                n.seed = seed;
                n.size = size;
                n.hp = HP;
                p.nests.push_back(n);
                placed = true;
            }
        }
    }
    p.infested = !p.nests.empty();
    p.sick = p.infested ? 1.0f : 0.0f;
    tint(p);
}

Vec2 ground(const Planet& p, const Planet::Nest& n) {
    float r = p.surfaceRadius(n.angle);
    return Vec2(p.center.x + cosd(n.angle) * r, p.center.y + sind(n.angle) * r);
}

Vec2 heart(const Planet& p, const Planet::Nest& n) {
    float r = p.surfaceRadius(n.angle) + HEART_UP * n.size;
    return Vec2(p.center.x + cosd(n.angle) * r, p.center.y + sind(n.angle) * r);
}

float radius(const Planet::Nest& n) { return HEART_R * n.size; }

int alive(const Planet& p) {
    int left = 0;
    for (const Planet::Nest& n : p.nests) left += n.hp > 0 ? 1 : 0;
    return left;
}

int nearest(const Planet& p, Vec2 world, float* along) {
    float a = atan2d(world.y - p.center.y, world.x - p.center.x);
    float perDeg = p.baseRadius * DEG2RAD;
    int best = -1;
    float bestD = 1e30f;
    for (int i = 0; i < (int)p.nests.size(); i++) {
        if (p.nests[i].hp <= 0) continue;
        float d = wrapDeg(p.nests[i].angle - a) * perDeg;
        if (std::fabs(d) < std::fabs(bestD)) { bestD = d; best = i; }
    }
    if (along) *along = best >= 0 ? bestD : 0.0f;
    return best;
}

bool blocksDig(const Planet& p, Vec2 world, float radius) {
    for (const Planet::Nest& n : p.nests) {
        if (n.hp <= 0) continue;
        Vec2 g = ground(p, n);
        if (dist(world.x, world.y, g.x, g.y) < NO_DIG + radius) return true;
    }
    return false;
}

void settle(Planet& p, bool on) {
    if (!p.infested) return;
    for (Planet::Nest& n : p.nests)
        if (n.hp <= 0) n.dead = 1000.0f;
    p.sick = on ? skyWith(p, alive(p)) : 0.0f;
    tint(p);
}

void update(Planet& p, float dt, bool on) {
    if (!p.infested) return;
    int left = 0;
    for (Planet::Nest& n : p.nests) {
        n.flash = std::fmax(0.0f, n.flash - dt);
        if (n.hp > 0) { left++; n.dead = -1.0f; }
        else n.dead = n.dead < 0.0f ? 0.0f : std::fmin(n.dead + dt, 1000.0f);
    }
    float want = on ? skyWith(p, left) : 0.0f;
    if (want == p.sick) return;
    float k = dt / CLEAR_TIME;
    p.sick = std::fabs(want - p.sick) <= k ? want : p.sick + (want > p.sick ? k : -k);
    tint(p);
}

void draw(Renderer2D& r, const Planet& p, const NearField::Frame& f, bool glowOnly) {
    if (p.nests.empty() || f.strength <= 0.01f) return;
    const float perDeg = p.baseRadius * DEG2RAD;
    const float span = f.halfSpanDeg + (ROOTS + 120.0f) / perDeg;
    const float t = f.time / 3.0f;                 // seconds (the frame clock runs at 3x)

    // The hour's light, lifted at night like the posts' so a nest can still
    // be made out.
    float lum = (f.light[0] + f.light[1] + f.light[2]) * (1.0f / 3.0f);
    float lift = lum < 0.42f && lum > 1e-4f ? 0.42f / lum : 1.0f;
    const float L[3] = {f.light[0] * lift, f.light[1] * lift, f.light[2] * lift};
    const float A = f.strength;
    auto lit = [&](const float* c, float a = 1.0f) { r.fill(c[0] * L[0], c[1] * L[1], c[2] * L[2], a * A); };
    // A sac: a dark rim, the light in it, a paler point, and its halo.
    auto sac = [&](float x, float y, float rad, float glow) {
        if (!glowOnly) {
            lit(INK);
            r.circle(x, y, rad + 1.3f, 16);
        }
        r.fill(SAC[0] * (0.55f + 0.45f * glow), SAC[1] * (0.60f + 0.40f * glow), SAC[2] * (0.6f + 0.4f * glow), A);
        r.circle(x, y, rad, 16);
        r.fill(0.92f, 1.0f, 0.78f, (0.45f + 0.4f * glow) * A);
        r.circle(x - rad * 0.28f, y - rad * 0.30f, rad * 0.36f, 10);
        r.setBlend(Renderer2D::Blend::Additive);
        r.fill(SAC[0], SAC[1], SAC[2], (0.07f + 0.13f * glow) * A);
        r.circle(x, y, rad * 2.7f, 20);
        r.setBlend(Renderer2D::Blend::Normal);
    };

    for (const Planet::Nest& n : p.nests) {
        if (std::fabs(wrapDeg(n.angle - f.viewAngle)) > span) continue;
        const bool dead = n.hp <= 0;
        // What is left of it: all of it alive; its roots wither after it
        // dies and the heart sinks to a husk.
        float grown = dead ? 1.0f - smooth(0.0f, WITHER, n.dead) : 1.0f;
        float sunk = dead ? smooth(0.0f, COLLAPSE, n.dead) : 0.0f;
        float phase = (float)(n.seed % 628u) * 0.01f;
        float pulse = 0.5f + 0.5f * sinf(t * 1.6f + phase);
        float tell = n.tell >= 0.0f ? clampf(n.tell, 0.0f, 1.0f) : 0.0f;
        float glow = dead ? 0.0f : clampf(0.45f + 0.35f * pulse + 0.9f * tell, 0.0f, 1.0f);

        // ---- The roots, creeping out along the ground either side ---------
        if (grown > 0.01f) {
            for (int side = -1; side <= 1; side += 2) {
                for (int k = 0; k < 12; k++) {
                    unsigned int h = n.seed * 31u + (unsigned int)(k * 2 + (side > 0 ? 1 : 0)) * 0x9e3779b1u;
                    float far = (float)k / 11.0f;
                    float along = side * (36.0f + (float)k * 21.0f + h01(h) * 13.0f) * n.size;
                    if (std::fabs(along) > ROOTS * n.size) continue;
                    float s = lerp(1.0f, 0.38f, far) * n.size * grown;
                    float depth = DEPTH + h01(h + 1u) * 12.0f;
                    float kind = h01(h + 2u);
                    float a = 0.0f;
                    Vec2 b = basePoint(p, n, along, depth, &a);
                    if (p.overWater(a)) continue;
                    r.pushMatrix();
                    r.translate(b.x, b.y);
                    r.rotate(a + 90.0f);
                    if (kind < 0.55f) {
                        // A root, humped out of the ground.
                        if (!glowOnly) {
                            lit(FLESH_SHADE);
                            r.ellipse(0.0f, 0.5f, 15.0f * s, 5.2f * s, 18);
                            lit(FLESH);
                            r.ellipse(-side * 2.0f * s, -1.2f * s, 10.0f * s, 3.4f * s, 16);
                        }
                    } else if (kind < 0.82f) {
                        // A thorn, leaning away from the heart.
                        if (!glowOnly) {
                            float sway = sinf(t * 1.1f + h01(h + 3u) * 6.28f) * 1.6f * s;
                            lit(FLESH_SHADE);
                            r.triangle(-4.2f * s, 0.5f, 4.2f * s, 0.5f, side * 7.0f * s + sway, -19.0f * s);
                            lit(FLESH);
                            r.triangle(-1.0f * s, 0.5f, 4.2f * s * (side > 0 ? 1.0f : 0.3f), 0.5f,
                                       side * 7.0f * s + sway, -19.0f * s);
                        }
                    } else {
                        // A bud with a little of the light in it.
                        if (!glowOnly) {
                            lit(FLESH_SHADE);
                            r.ellipse(0.0f, -3.0f * s, 6.5f * s, 7.0f * s, 16);
                        }
                        if (!dead) sac(0.5f * s, -4.6f * s, 2.9f * s, 0.35f + 0.5f * (0.5f + 0.5f * sinf(t * 1.3f + h01(h + 4u) * 6.28f)));
                    }
                    r.popMatrix();
                }
            }
        }

        // ---- The heart ------------------------------------------------------
        float a = 0.0f;
        Vec2 b = basePoint(p, n, 0.0f, DEPTH, &a);
        float sunSide = (-sind(n.angle) * f.toSun.x + cosd(n.angle) * f.toSun.y) >= 0.0f ? 1.0f : -1.0f;
        float S = n.size;
        r.pushMatrix();
        r.translate(b.x, b.y);
        r.rotate(a + 90.0f);
        r.scale(S, S);
        if (!glowOnly) {
            // The ground it has taken.
            lit(FLESH_SHADE, 0.9f);
            r.ellipse(0.0f, 1.0f, 50.0f * lerp(1.0f, 0.7f, sunk), 7.0f, 26);
        }
        // It breathes, swells before it bursts, and sinks when it dies.
        float breathe = dead ? 1.0f : 1.0f + 0.03f * sinf(t * 1.6f + phase) + 0.10f * tell;
        r.scale(breathe * lerp(1.0f, 1.12f, sunk), breathe * lerp(1.0f, 0.30f, sunk));
        float body[3], bodyLit[3], shade[3];
        for (int i = 0; i < 3; i++) {
            body[i] = lerp(FLESH[i], HUSK[i], sunk);
            bodyLit[i] = lerp(FLESH_LIT[i], HUSK[i] * 1.25f, sunk);
            shade[i] = lerp(FLESH_SHADE[i], HUSK[i] * 0.62f, sunk);
        }
        if (!glowOnly) {
            // Thorns in a crown on top, behind the bulb.
            for (int k = 0; k < 3; k++) {
                float x = -13.0f + 13.0f * (float)k;
                float lean = (float)(k - 1) * 9.0f + sinf(t * 0.9f + phase + (float)k * 1.7f) * 2.2f * (dead ? 0.0f : 1.0f);
                float top = -76.0f + fabsf((float)(k - 1)) * 9.0f;
                lit(shade);
                r.triangle(x - 5.5f, -48.0f, x + 5.5f, -48.0f, x + lean, top);
            }
            // Lobes low on either side, the bulb, its lit side.
            lit(shade);
            r.ellipse(-24.0f, -12.0f, 16.0f, 14.0f, 22);
            r.ellipse(23.0f, -10.0f, 14.0f, 12.0f, 20);
            lit(body);
            r.ellipse(0.0f, -29.0f, 27.0f, 31.0f, 30);
            lit(bodyLit);
            r.ellipse(sunSide * 7.0f, -34.0f, 17.0f, 22.0f, 24);
            // Ribs up its front.
            lit(shade);
            r.line(-15.0f, -3.0f, -19.0f, -40.0f, 2.4f);
            r.line(1.0f, -1.0f, -1.0f, -56.0f, 2.4f);
            r.line(16.0f, -3.0f, 19.0f, -38.0f, 2.4f);
            // A cut shows: lit up for a moment.
            if (n.flash > 0.0f) {
                r.fill(1.0f, 1.0f, 0.92f, 0.7f * (n.flash / 0.18f) * A);
                r.ellipse(0.0f, -29.0f, 27.0f, 31.0f, 30);
            }
        }
        // The sacs: one for every two cuts it has left; the rest are scars.
        static const float SACS[5][3] = {
            {-10.0f, -38.0f, 6.6f}, {9.0f, -45.0f, 5.6f}, {12.0f, -24.0f, 6.2f}, {-14.0f, -19.0f, 5.2f}, {0.0f, -29.0f, 7.2f}};
        int lights = dead ? 0 : (n.hp + 1) / 2;
        for (int k = 0; k < 5; k++) {
            if (k < 5 - lights) {
                if (!glowOnly) {
                    lit(INK);
                    r.circle(SACS[k][0], SACS[k][1], SACS[k][2] * 0.8f, 12);
                }
            } else {
                // (The one being cut at is dimmer when it has one cut left in it.)
                bool half = k == 5 - lights && (n.hp & 1);
                sac(SACS[k][0], SACS[k][1], SACS[k][2], glow * (half ? 0.45f : 1.0f));
            }
        }
        if (!dead) {
            r.setBlend(Renderer2D::Blend::Additive);
            // About to burst: the whole of it lights.
            if (tell > 0.0f) {
                r.fill(SAC[0], SAC[1], SAC[2], 0.30f * tell * A);
                r.ellipse(0.0f, -29.0f, 40.0f, 44.0f, 28);
            }
            // What it breathes out: motes rising off it.
            for (int k = 0; k < 7; k++) {
                float u = t * 0.12f + (float)k / 7.0f + phase;
                u -= floorf(u);
                float x = sinf((float)k * 2.4f + u * 5.0f + phase) * 16.0f + ((float)k - 3.0f) * 4.0f;
                float y = -52.0f - u * 78.0f;
                r.fill(SAC[0], SAC[1], SAC[2], 0.55f * sinf(3.14159f * u) * A);
                r.circle(x, y, 1.5f, 8);
            }
            r.setBlend(Renderer2D::Blend::Normal);
        }
        r.popMatrix();
    }
}

}  // namespace Infestation
