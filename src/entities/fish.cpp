#include "fish.h"
#include "../world/nearfield.h"
#include <algorithm>
#include <cmath>

// Fish: where the schools are, how each fish swims (all of it worked out from
// the clock: see fish.h), and how one is drawn — flat shapes: a lens of a
// body in one colour with a paler belly, a tail that wags, a back fin, an
// eye.
namespace {

constexpr float CELL = 260.0f;          // a stretch of water this long has (at most) one school of its own
constexpr float MIN_DEEP = 24.0f;       // none where the water is shallower than this at a school's home...
constexpr float EDGE_DEEP = 12.0f;      // ...and a school turns back where it shoals to this
constexpr float BIG_DEEP = 70.0f;       // the big ones: only where it is this deep...
constexpr float BIG_EDGE = 36.0f;       // ...and they keep to water this deep
constexpr float ROAM = 420.0f;          // the furthest a school goes either side of its home
constexpr float SPEED = 26.0f;          // a school's cruising speed, units a second (a swimmer makes about 120)
constexpr float FOLLOW = 0.55f;         // seconds each fish of a school is behind the one ahead
constexpr float JUMP_EVERY = 11.0f;     // seconds from one chance to leap to a fish's next...
constexpr float JUMP_CHANCE = 0.085f;   // ...which it takes about one time in twelve
constexpr float JUMP_RUN = 0.45f;       // seconds rising to the surface
constexpr float JUMP_DIVE = 0.55f;      // ...going back down after...
constexpr float JUMP_REST = 2.0f;       // ...and falling back into its place in the school
constexpr float JUMP_G = 230.0f;        // how fast it falls, units / s^2
constexpr float DART = 9.0f;            // passing something it cannot get round, it is past it in the time it would swim twice this
constexpr float TWO_PI = 6.2831853f;

unsigned int mix(unsigned int a, unsigned int b) {
    unsigned int h = a * 0x9e3779b1u ^ (b + 0x7f4a7c15u + (a << 6) + (a >> 2));
    h ^= h >> 15; h *= 0x2c1b3c6du;
    h ^= h >> 12; h *= 0x297a2d39u;
    h ^= h >> 15;
    return h;
}
// One of three ten-bit numbers out of a hash, 0..1.
float part(unsigned int h, int which) { return (float)((h >> (which * 10)) & 0x3ffu) / 1023.0f; }
float smooth(float x) { x = x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x); return x * x * (3.0f - 2.0f * x); }
float wave(double x) { return sinf((float)std::fmod(x, 6.283185307179586)); }

void rgbToHsv(const float c[3], float& h, float& s, float& v) {
    float mx = std::max(c[0], std::max(c[1], c[2])), mn = std::min(c[0], std::min(c[1], c[2])), d = mx - mn;
    v = mx;
    s = mx > 1e-5f ? d / mx : 0.0f;
    if (d < 1e-5f) { h = 200.0f; return; }
    if (mx == c[0]) h = 60.0f * std::fmod((c[1] - c[2]) / d + 6.0f, 6.0f);
    else if (mx == c[1]) h = 60.0f * ((c[2] - c[0]) / d + 2.0f);
    else h = 60.0f * ((c[0] - c[1]) / d + 4.0f);
}
void hsvToRgb(float h, float s, float v, float out[3]) {
    h = std::fmod(std::fmod(h, 360.0f) + 360.0f, 360.0f) / 60.0f;
    float c = v * s, x = c * (1.0f - std::fabs(std::fmod(h, 2.0f) - 1.0f)), m = v - c;
    float r = 0, g = 0, b = 0;
    switch ((int)h) {
        case 0: r = c; g = x; break;
        case 1: r = x; g = c; break;
        case 2: g = c; b = x; break;
        case 3: g = x; b = c; break;
        case 4: r = x; b = c; break;
        default: r = c; b = x; break;
    }
    out[0] = r + m; out[1] = g + m; out[2] = b + m;
}

// The world's water, as the schools see it.
struct Water {
    const Planet& p;
    float perDeg;               // world units along the ground to a degree
    float top;                  // the surface (a radius)
    int cells;                  // stretches round the world (a whole number: no seam)
    float cellDeg;
    explicit Water(const Planet& planet) : p(planet) {
        perDeg = std::max(1.0f, p.baseRadius) * DEG2RAD;
        top = p.seaRadius();
        cells = std::max(4, (int)roundf(360.0f * perDeg / CELL));
        cellDeg = 360.0f / (float)cells;
    }
    float depth(float angleDeg) const { return top - p.surfaceRadius(angleDeg); }
};

// The school (or the one big fish) of a stretch of water, if it has one.
struct School {
    bool any = false, big = false;
    unsigned int h = 0;
    float home = 0.0f;          // where it lives, degrees round the world
    float lo = 0.0f, hi = 0.0f; // how far it goes either side of that, units along the ground (lo <= 0 <= hi)
    int count = 0;
};
School schoolAt(const Water& w, int cell, bool big, float amount) {
    School s;
    s.big = big;
    int cw = ((cell % w.cells) + w.cells) % w.cells;
    s.h = mix((unsigned int)cw * 2u + (big ? 1u : 0u), w.p.seed ^ 0x0f15b00du);
    if (part(s.h, 0) >= (big ? 0.22f : 0.62f) * amount) return s;
    s.home = ((float)cell + 0.2f + 0.6f * part(s.h, 1)) * w.cellDeg;
    if (w.depth(s.home) < (big ? BIG_DEEP : MIN_DEEP)) return s;
    // Out from home each way, as far as the water stays deep enough.
    float need = big ? BIG_EDGE : EDGE_DEEP;
    const float step = 16.0f;
    for (s.hi = 0.0f; s.hi < ROAM; s.hi += step)
        if (w.depth(s.home + (s.hi + step) / w.perDeg) < need) break;
    for (s.lo = 0.0f; s.lo > -ROAM; s.lo -= step)
        if (w.depth(s.home + (s.lo - step) / w.perDeg) < need) break;
    s.count = big ? 1 : 3 + (int)(part(s.h, 2) * 5.99f);
    s.any = true;
    return s;
}

// Where a school's leader is at a time: how far along the ground from home,
// and how high in the water (0 on the bed .. 1 at the surface). Back and
// forth along its stretch, never twice the same, rising and sinking slowly.
struct Pose { float x, high; };
Pose pathAt(const School& s, double T) {
    float half = 0.5f * (s.hi - s.lo), mid = 0.5f * (s.hi + s.lo);
    unsigned int g = mix(s.h, 0x51u);
    double rate = (double)(s.big ? SPEED * 0.6f : SPEED) / (double)std::max(half, 40.0f);
    float S = 0.72f * wave(rate * T + part(g, 0) * TWO_PI) + 0.28f * wave(rate * 0.41 * T + part(g, 1) * TWO_PI);
    float D = s.big ? 0.36f + 0.20f * wave(0.17 * T + part(g, 2) * TWO_PI)
                    : 0.50f + 0.30f * wave(0.23 * T + part(g, 2) * TWO_PI) + 0.12f * wave(0.61 * T + part(s.h, 2) * TWO_PI);
    return {mid + half * S, D};
}

// One fish, drawn. `at`: its middle (world). `up` / `along`: the world's up
// there and the way angles grow. `face`: +1 heading along, -1 the other way.
// `squash`: 1 side on .. near 0 turning round. `tilt`: nose up (radians).
void drawOne(Renderer2D& r, Vec2 at, Vec2 up, Vec2 along, float face, float squash, float tilt, float len,
             const Fish::Kind& k, float wag, const float back[3], const float belly[3], const float fins[3],
             float alpha, float px) {
    float c = cosf(tilt), s = sinf(tilt);
    Vec2 hd = along * (face * c) + up * s;              // the way its nose points
    Vec2 tp = up * c - along * (face * s);              // ...and its back
    float L = len, H = 0.5f * len * k.deep;
    auto pt = [&](float x, float y) { return at + hd * (x * L * squash) + tp * (y * H); };
    auto tri = [&](Vec2 a, Vec2 b, Vec2 cc) { r.triangle(a.x, a.y, b.x, b.y, cc.x, cc.y); };

    // Tail and back fin first: the body lies over their roots.
    float sway = sinf(wag) * 0.55f;
    r.fill(fins[0], fins[1], fins[2], alpha);
    Vec2 rootA = pt(-0.34f, 0.24f), rootB = pt(-0.34f, -0.24f);
    Vec2 tipA = pt(-0.38f - 0.26f * k.tail, 0.95f * k.tail + sway), tipB = pt(-0.38f - 0.26f * k.tail, -0.95f * k.tail + sway);
    if (k.forked) {
        Vec2 notch = pt(-0.38f - 0.10f * k.tail, sway * 0.5f);
        tri(rootA, tipA, notch);
        tri(rootB, tipB, notch);
        tri(rootA, rootB, notch);
    } else {
        tri(rootA, tipA, tipB);
        tri(rootA, tipB, rootB);
    }
    tri(pt(0.14f, 0.85f), pt(-0.20f, 0.66f), pt(-0.13f, 1.0f + 0.95f * k.fin));

    // The body: a lens, nose to tail root.
    Vec2 body[9] = {pt(0.50f, 0.0f), pt(0.30f, 0.80f), pt(0.05f, 1.0f), pt(-0.20f, 0.72f), pt(-0.40f, 0.22f),
                    pt(-0.40f, -0.22f), pt(-0.20f, -0.72f), pt(0.05f, -1.0f), pt(0.30f, -0.80f)};
    r.fill(back[0], back[1], back[2], alpha);
    r.convexPolygon(body, 9);
    if (k.band && L > 5.0f * px) {
        r.fill(fins[0], fins[1], fins[2], alpha);
        Vec2 a = pt(0.11f, 0.93f), b = pt(0.19f, 0.88f), cc = pt(0.19f, -0.30f), d = pt(0.11f, -0.30f);
        r.quad(a.x, a.y, b.x, b.y, cc.x, cc.y, d.x, d.y);
    }
    Vec2 under[5] = {pt(0.42f, -0.30f), pt(0.30f, -0.80f), pt(0.05f, -1.0f), pt(-0.20f, -0.72f), pt(-0.37f, -0.30f)};
    r.fill(belly[0], belly[1], belly[2], alpha);
    r.convexPolygon(under, 5);
    // Its eye, when it is big enough on screen to have one.
    if (L * squash > 7.0f * px) {
        Vec2 eye = pt(0.33f, 0.24f);
        r.fill(fins[0] * 0.45f, fins[1] * 0.45f, fins[2] * 0.45f, alpha);
        r.circle(eye.x, eye.y, std::max(0.7f * px, L * 0.055f), 8);
    }
}

}  // namespace

namespace Fish {

Kind kind(const Planet& p) {
    Kind k;
    unsigned int h = mix(p.seed, 0x0f15b00du), g = mix(h, 0x7u);
    k.len = 10.0f + 4.5f * part(h, 0);
    k.deep = 0.30f + 0.32f * part(h, 1);
    k.tail = 0.80f + 0.50f * part(h, 2);
    k.forked = (g & 1u) != 0u;
    k.fin = 0.35f + 0.65f * part(g, 1);
    k.band = (g >> 1) % 3u == 0u;
    // Its colour: from the far side of the wheel from the water it lives
    // in, so it shows (round a teal sea, anything from violet through red to
    // yellow).
    float wh, ws, wv;
    rgbToHsv(p.look.water, wh, ws, wv);
    hsvToRgb(wh + 110.0f + 140.0f * part(g, 2), 0.50f + 0.25f * part(h, 1), 0.88f, k.back);
    for (int i = 0; i < 3; i++) {
        k.belly[i] = k.back[i] + (1.0f - k.back[i]) * 0.62f;
        k.fins[i] = k.back[i] * 0.62f;
    }
    return k;
}

int draw(Renderer2D& r, const Planet& p, const View& v, const Threat* threats, int nThreats,
         std::vector<Splash>* splashes, int* inAir, float* closest) {
    if (inAir) *inAir = 0;
    if (closest) *closest = -1.0f;
    if (!p.sea || v.amount <= 0.0f || v.alpha <= 0.01f) return 0;
    Water w(p);
    Kind k = kind(p);
    float light[3];
    for (int i = 0; i < 3; i++) light[i] = std::max(0.30f, std::min(1.0f, v.light[i]));
    float back[3], belly[3], fins[3], bigBack[3];
    for (int i = 0; i < 3; i++) {
        back[i] = k.back[i] * light[i];
        belly[i] = k.belly[i] * light[i];
        fins[i] = k.fins[i] * light[i];
        bigBack[i] = back[i] * 0.66f;                   // the big ones are darker
    }

    Vec2 rel = v.focus - p.center;
    float viewAngle = atan2d(rel.y, rel.x);
    float span = (v.reach + ROAM + 80.0f) / w.perDeg;
    int c0 = (int)floorf((viewAngle - span) / w.cellDeg), c1 = (int)ceilf((viewAngle + span) / w.cellDeg);
    int drawn = 0;
    for (int c = c0; c <= c1; c++) {
        for (int kindOf = 0; kindOf < 2; kindOf++) {
            School s = schoolAt(w, c, kindOf == 1, v.amount);
            if (!s.any) continue;
            for (int i = 0; i < s.count; i++) {
                unsigned int fh = mix(s.h, 0x1000u + (unsigned int)i), fg = mix(fh, 0x33u);
                float len = s.big ? k.len * (2.3f + 0.9f * part(fh, 0)) : k.len * (0.78f + 0.44f * part(fh, 0));
                float keep = 0.5f * len * k.deep + 3.0f;        // clear of the bed and the surface
                // Each follows the leader's line, a little behind the one
                // ahead and a little above or below it.
                double T = v.clock - (double)i * FOLLOW - (double)part(fh, 1) * 0.3;
                // (Where there is little room to swim, they have no line to
                // string out along: spread them over what room there is.)
                float half = 0.5f * (s.hi - s.lo);
                float off = (part(fh, 2) - 0.5f) * (9.0f + std::min(60.0f, std::max(0.0f, 70.0f - half))), lift = part(fg, 0) - 0.5f;
                // Where the line puts it at a time: an angle and a radius.
                // False where there is no water for it there.
                auto place = [&](double when, float& ang, float& rad, float& lo, float& hi, float& x) {
                    Pose a = pathAt(s, when);
                    x = a.x + off;
                    ang = s.home + x / w.perDeg;
                    lo = p.surfaceRadius(ang) + keep;
                    hi = w.top - keep;
                    if (hi <= lo) return false;
                    rad = lo + a.high * (hi - lo) + lift * std::min(26.0f, (hi - lo) * 0.5f);
                    rad = rad < lo ? lo : (rad > hi ? hi : rad);
                    return true;
                };
                float ang, rad, lo, hi, x, ang0, rad0, lo0, hi0, x0;
                if (!place(T, ang, rad, lo, hi, x) || !place(T - 0.1, ang0, rad0, lo0, hi0, x0)) continue;
                float vx = (x - x0) / 0.1f, vr = (rad - rad0) / 0.1f;       // units a second: along the ground, and up
                float face = vx >= 0.0f ? 1.0f : -1.0f;
                // Thin as it turns round, which it does at the slowest part of its own swim.
                float cruise = (s.big ? SPEED * 0.6f : SPEED) * half / std::max(half, 40.0f);
                float squash = std::max(0.2f, std::min(1.0f, std::fabs(vx) / std::max(0.8f, 0.22f * cruise)));
                float tilt = atan2f(vr, std::max(6.0f, std::fabs(vx)));
                tilt = tilt < -0.6f ? -0.6f : (tilt > 0.6f ? 0.6f : tilt);
                float wagRate = 7.0f;
                bool air = false;

                // A leap. Each fish gets a chance every so often, and takes
                // it now and then, if there is water to come down in.
                if (!s.big) {
                    double slot = v.clock + (double)i * 3.7 + (double)part(fg, 1) * JUMP_EVERY;
                    double n = std::floor(slot / JUMP_EVERY);
                    float tau = (float)(slot - n * JUMP_EVERY);
                    unsigned int jh = mix(fh, (unsigned int)(long long)n);
                    float apex = 11.0f + 15.0f * part(jh, 1), v0 = sqrtf(2.0f * JUMP_G * apex), aloft = 2.0f * v0 / JUMP_G;
                    if (part(jh, 0) < JUMP_CHANCE && tau < JUMP_RUN + aloft + JUMP_REST) {
                        // Where it leaves the water, which way it is going
                        // then, and how far on it comes down.
                        double leave = T - (double)tau + (double)JUMP_RUN;
                        Pose a = pathAt(s, leave), b = pathAt(s, leave - 0.1);
                        float dir = a.x >= b.x ? 1.0f : -1.0f, far = 24.0f + 14.0f * part(jh, 2);
                        float from = s.home + (a.x + off) / w.perDeg;
                        if (w.depth(from) >= 18.0f && w.depth(from + dir * far / w.perDeg) >= 16.0f) {
                            // Carried forward by it, then dropping back into its place.
                            float carry = tau < JUMP_RUN ? 0.15f * smooth(tau / JUMP_RUN)
                                        : tau < JUMP_RUN + aloft ? 0.15f + 0.85f * (tau - JUMP_RUN) / aloft
                                        : 1.0f - smooth((tau - JUMP_RUN - aloft) / JUMP_REST);
                            ang += dir * far * carry / w.perDeg;
                            // The bed where that puts it: not into it.
                            lo = p.surfaceRadius(ang) + keep;
                            rad = std::max(rad, std::min(lo, w.top - keep));
                            float speed = std::fabs(vx) + far * 0.85f / aloft;
                            if (tau < JUMP_RUN) {
                                float e = smooth(tau / JUMP_RUN);
                                rad = rad + (w.top - rad) * e;
                                tilt = tilt + (atan2f(v0, speed) - tilt) * e;
                                face = dir; squash = std::max(squash, e);
                                wagRate = 16.0f;
                            } else if (tau < JUMP_RUN + aloft) {
                                float t = tau - JUMP_RUN;
                                rad = w.top + v0 * t - 0.5f * JUMP_G * t * t;
                                tilt = atan2f(v0 - JUMP_G * t, speed);
                                face = dir; squash = 1.0f;
                                wagRate = 22.0f;
                                air = true;
                            } else if (tau < JUMP_RUN + aloft + JUMP_DIVE) {
                                float e = smooth((tau - JUMP_RUN - aloft) / JUMP_DIVE);
                                rad = w.top + (rad - w.top) * e;
                                tilt = -atan2f(v0, speed) * (1.0f - e) + tilt * e;
                                face = dir; squash = std::max(squash, 1.0f - e);
                            }
                            // The moments it breaks the surface, going out and coming in.
                            if (splashes) {
                                bool out = tau >= JUMP_RUN && tau - v.dt < JUMP_RUN;
                                bool in = tau >= JUMP_RUN + aloft && tau - v.dt < JUMP_RUN + aloft;
                                if (out || in) splashes->push_back({Vec2(cosd(ang), sind(ang)) * w.top, len * (in ? 0.75f : 0.5f)});
                            }
                        }
                    }
                }

                Vec2 up(cosd(ang), sind(ang)), along(-up.y, up.x);
                Vec2 at = up * rad;
                // Keeping clear: pushed away from whatever is near, as far as the water allows.
                float fright = 0.0f;
                if (!air) {
                    float top = w.top - keep;
                    // Round the world from an angle, as far as there is water
                    // for it (the shore stops it), and the bed there.
                    auto swimTo = [&](float from, float side, float& bed) {
                        float to = from + side;
                        bed = p.surfaceRadius(to) + keep;
                        if (bed < top) return to;
                        float wet = 0.0f, dry = 1.0f;
                        for (int q = 0; q < 6; q++) {
                            float m = 0.5f * (wet + dry);
                            if (p.surfaceRadius(from + side * m) + keep < top) wet = m; else dry = m;
                        }
                        to = from + side * wet;
                        bed = std::min(p.surfaceRadius(to) + keep, top);
                        return to;
                    };
                    for (int t = 0; t < nThreats; t++) {
                        const Threat& th = threats[t];
                        Vec2 d = at - th.local;
                        float dist = d.length(), reach = th.reach + len;
                        if (dist >= reach) continue;
                        float want = dist + (reach - dist) * 0.75f;         // how far off it would be
                        Vec2 away = dist > 1.0f ? d * (1.0f / dist) : along;
                        // Straight away from it...
                        Vec2 to = th.local + away * want;
                        float bed, ang2 = swimTo(ang, (to - at).dot(along) / w.perDeg, bed), rad2 = to.length();
                        rad2 = rad2 < bed ? bed : (rad2 > top ? top : rad2);
                        // ...and where the bed or the surface stops it short
                        // of that, the rest of the way along the water, on
                        // the side of it that it is on. So in water too
                        // shallow to go over or under, it hangs back, and
                        // when its way takes it past, it darts by.
                        float beside = d.dot(along);
                        bool dart = false;
                        {
                            Vec2 up2(cosd(ang2), sind(ang2)), along2(-up2.y, up2.x);
                            Vec2 off = up2 * rad2 - th.local;
                            float high = off.dot(up2), across = off.dot(along2);
                            float room = want * want - high * high;
                            if (room > across * across + 1.0f) {
                                float side = beside / DART;
                                side = side < -1.0f ? -1.0f : (side > 1.0f ? 1.0f : side);
                                float target = side * sqrtf(room);
                                if (std::fabs(target) > std::fabs(across)) {
                                    ang2 = swimTo(ang2, (target - across) / w.perDeg, bed);
                                    rad2 = rad2 < bed ? bed : (rad2 > top ? top : rad2);
                                    dart = std::fabs(beside) < DART;
                                }
                            }
                        }
                        float k2 = (reach - dist) / reach;
                        if (k2 > fright) {
                            fright = k2;
                            // It faces the way it is going, which close to
                            // something that is itself moving is mostly the
                            // way it is being driven.
                            float driven = th.vel.dot(along);
                            float going = dart ? vx : (1.0f - 0.75f * k2) * vx + 0.75f * driven;
                            if (std::fabs(going) > 2.0f) face = going > 0.0f ? 1.0f : -1.0f;
                            if (dart || std::fabs(driven) > 8.0f) squash = 1.0f;
                        }
                        ang = ang2; rad = rad2;
                        up = Vec2(cosd(ang), sind(ang)); along = Vec2(-up.y, up.x);
                        at = up * rad;
                    }
                }

                Vec2 world = p.center + at - up * NearField::WALK_DROP;
                if ((world - v.focus).length() > v.reach + len * 2.0f) continue;
                float wag = (float)std::fmod(v.clock * (double)(wagRate + 9.0f * fright) + (double)i * 1.3 + (double)part(fh, 1) * 6.0,
                                             6.283185307179586);
                drawOne(r, world, up, along, face, squash, tilt, len, k, wag, s.big ? bigBack : back, belly, fins, v.alpha, v.px);
                drawn++;
                if (air && inAir) (*inAir)++;
                if (closest && nThreats > 0 && !air) {
                    float d = (at - threats[0].local).length();
                    if (*closest < 0.0f || d < *closest) *closest = d;
                }
            }
        }
    }
    return drawn;
}

float nearest(const Planet& p, float angleDeg, float amount, bool big) {
    if (!p.sea) return -1000.0f;
    Water w(p);
    int here = (int)floorf(angleDeg / w.cellDeg);
    for (int d = 0; d <= w.cells / 2 + 1; d++) {
        for (int side = 0; side < 2; side++) {
            School s = schoolAt(w, here + (side ? -d : d), big, amount);
            if (s.any) return std::fmod(std::fmod(s.home, 360.0f) + 540.0f, 360.0f) - 180.0f;
        }
    }
    return -1000.0f;
}

}  // namespace Fish
