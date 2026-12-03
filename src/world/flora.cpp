// A world's plant species, and how a plant is grown from one (flora.h).
#include "flora.h"
#include <algorithm>
#include <cmath>

namespace Flora {

namespace {

const float PI = 3.14159265f;
const float RAD = PI / 180.0f;

float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
float mixf(float a, float b, float t) { return a + (b - a) * t; }

// A stable 0..1 value for a pair of numbers.
float hash01(unsigned int a, unsigned int b) {
    unsigned int h = a * 0x9E3779B1u ^ (b + 0x7F4A7C15u) * 0x85EBCA6Bu;
    h ^= h >> 15; h *= 0x2C1B3C6Du;
    h ^= h >> 12; h *= 0x297A2D39u;
    h ^= h >> 15;
    return (h >> 8) * (1.0f / 16777216.0f);
}

struct Rng {
    unsigned int state;
    explicit Rng(unsigned int s) : state(s ? s : 1) {}
    unsigned int next() {
        state = state * 1664525u + 1013904223u;
        return state;
    }
    float next01() { return (next() >> 8) * (1.0f / 16777216.0f); }
    float range(float a, float b) { return a + next01() * (b - a); }
    int irange(int a, int b) { return a + (int)(next01() * (float)(b - a + 1) * 0.9999f); }   // a .. b
    bool chance(float p) { return next01() < p; }
    // One of n things, by weight.
    int pick(const float* w, int n) {
        float sum = 0.0f;
        for (int i = 0; i < n; i++) sum += w[i];
        float x = next01() * sum;
        for (int i = 0; i < n; i++) {
            if (w[i] <= 0.0f) continue;
            if (x < w[i]) return i;
            x -= w[i];
        }
        for (int i = n - 1; i > 0; i--) if (w[i] > 0.0f) return i;
        return 0;
    }
};

struct At { float x, y, ang; };

// The point a share `t` of the way along a limb that starts at (x, y) heading
// `ang` (degrees, clockwise from straight up), is `len` long and turns `bend`
// degrees on the way: an arc.
At along(float x, float y, float ang, float len, float bend, float t) {
    float a0 = ang * RAD, b = bend * RAD;
    if (fabsf(b) < 1e-3f) return At{x + sinf(a0) * len * t, y + cosf(a0) * len * t, ang};
    float k = len / b, a1 = a0 + b * t;
    return At{x + k * (cosf(a0) - cosf(a1)), y + k * (sinf(a1) - sinf(a0)), ang + bend * t};
}

// One plant being grown.
struct Grow {
    const Species& s;
    Canvas& out;
    unsigned int seed;
    float H, clock, phase, px;
    Part part = Whole;          // which of it is wanted
    float wind = 0.0f;          // how hard it blows across it, -1 .. 1
    float first = 0.0f;         // (Canopy: the length of the limbs off the trunk)
    bool stem = false;          // what is being drawn now is the bare stem

    // Stable numbers for a part of the plant (`node`), whatever else is or
    // is not drawn: detail left out for being too small moves nothing else.
    float rnd(unsigned int node, unsigned int salt) const { return hash01(seed + node * 0x632BE5ABu, salt + s.id); }
    float rr(unsigned int node, unsigned int salt, float a, float b) const { return a + (b - a) * rnd(node, salt); }
    float pace = 1.0f;          // how fast it moves in the air beside a small plant (see draw)
    // Degrees of movement in the air, for something `gain` far out on the plant.
    // In a wind it leans downwind and moves further; and faster, but that
    // is the clock's doing (it runs on faster in a gust: the wind's strength
    // must never multiply a clock here, or every change in the wind is a
    // jump in where the plant is, bigger the longer the game has run).
    float sway(float gain, unsigned int node) const {
        float blow = fabsf(wind);
        return (sinf(clock * pace + phase + (float)(node % 89u) * 0.47f) * (1.0f + 1.4f * blow) + wind * 2.2f) * s.sway * gain;
    }

    // (Every shape goes out through here, which knows which part is wanted.)
    void emit(const float* p, int n) {
        if (part == Whole || (part == Stem) == stem) out.poly(p, n);
    }
    void tri(float x1, float y1, float x2, float y2, float x3, float y3) {
        float p[6] = {x1, y1, x2, y2, x3, y3};
        emit(p, 3);
    }
    void quad(float x1, float y1, float x2, float y2, float x3, float y3, float x4, float y4) {
        float p[8] = {x1, y1, x2, y2, x3, y3, x4, y4};
        emit(p, 4);
    }
    // An ellipse, its own up turned to `rot`.
    void oval(float cx, float cy, float rx, float ry, float rot = 0.0f) {
        float big = rx > ry ? rx : ry;
        if (big < px * 0.6f) return;
        int n = (int)clampf(4.0f + sqrtf(big / px) * 1.6f, 6.0f, 20.0f);
        float p[48], c = cosf(rot * RAD), sn = sinf(rot * RAD);
        for (int i = 0; i < n; i++) {
            float a = 2.0f * PI * (float)i / (float)n, ex = cosf(a) * rx, ey = sinf(a) * ry;
            p[2 * i] = cx + ex * c + ey * sn;
            p[2 * i + 1] = cy - ex * sn + ey * c;
        }
        emit(p, n);
    }
    // The part of an ellipse from angle a0 to a1 (degrees, anticlockwise from
    // its right), closed straight across: a dome, a bell.
    void arc(float cx, float cy, float rx, float ry, float rot, float a0, float a1) {
        float big = rx > ry ? rx : ry;
        if (big < px * 0.6f) return;
        int n = (int)clampf(4.0f + sqrtf(big / px) * 1.3f, 5.0f, 16.0f);
        float p[48], c = cosf(rot * RAD), sn = sinf(rot * RAD);
        for (int i = 0; i < n; i++) {
            float a = (a0 + (a1 - a0) * (float)i / (float)(n - 1)) * RAD, ex = cosf(a) * rx, ey = sinf(a) * ry;
            p[2 * i] = cx + ex * c + ey * sn;
            p[2 * i + 1] = cy - ex * sn + ey * c;
        }
        emit(p, n);
    }

    // A limb: w0 wide at its foot and w1 at its tip, with a lit left half
    // where it is thick enough to show one. Returns where it ends.
    At limb(float x, float y, float ang, float len, float w0, float w1, float bend, Tone shade, Tone lit) {
        At end = along(x, y, ang, len, bend, 1.0f);
        if (len < px * 0.8f) return end;
        int n = (int)clampf(ceilf(fabsf(bend) / 13.0f), 1.0f, 7.0f);
        if (len < px * 10.0f && n > 2) n = 2;
        bool two = shade != lit && (w0 > w1 ? w0 : w1) > px * 3.0f;
        float thin = px * 0.9f;         // never thinner than about a pixel: a thin stem would flicker away
        At a{x, y, ang};
        for (int i = 0; i < n; i++) {
            At b = along(x, y, ang, len, bend, (float)(i + 1) / (float)n);
            float wa = std::max(mixf(w0, w1, (float)i / (float)n), thin) * 0.5f;
            float wb = std::max(mixf(w0, w1, (float)(i + 1) / (float)n), thin) * 0.5f;
            float ax = cosf(a.ang * RAD), ay = -sinf(a.ang * RAD);       // the way to its right, at a
            float bx = cosf(b.ang * RAD), by = -sinf(b.ang * RAD);       // ...and at b
            if (two) {
                out.tone(lit);
                quad(a.x - ax * wa, a.y - ay * wa, a.x, a.y, b.x, b.y, b.x - bx * wb, b.y - by * wb);
                out.tone(shade);
                quad(a.x, a.y, a.x + ax * wa, a.y + ay * wa, b.x + bx * wb, b.y + by * wb, b.x, b.y);
            } else {
                out.tone(shade);
                quad(a.x - ax * wa, a.y - ay * wa, a.x + ax * wa, a.y + ay * wa,
                     b.x + bx * wb, b.y + by * wb, b.x - bx * wb, b.y - by * wb);
            }
            a = b;
        }
        return end;
    }
    // The rounded end of a thick limb.
    void cap(const At& e, float w, Tone shade, Tone lit) {
        if (w < px * 3.0f) return;
        float rx = cosf(e.ang * RAD), ry = -sinf(e.ang * RAD);
        out.tone(shade);
        oval(e.x, e.y, w * 0.5f, w * 0.5f);
        out.tone(lit);
        oval(e.x - rx * w * 0.25f, e.y - ry * w * 0.25f, w * 0.25f, w * 0.5f, e.ang);
    }

    // A leaf from (x, y) pointing `ang`: a lit half and a shaded half, the
    // lit one uppermost.
    void leaf(float x, float y, float ang, float len, float wid, Leaf shape) {
        if (len < px * 1.2f) return;
        float dx = sinf(ang * RAD), dy = cosf(ang * RAD), rx = dy, ry = -dx;
        if (shape == Round) {
            float r = len * 0.46f, cx = x + dx * len * 0.56f, cy = y + dy * len * 0.56f;
            out.tone(LeafShade);
            oval(cx, cy, r, r);
            out.tone(LeafLit);
            oval(cx - r * 0.16f, cy + r * 0.16f, r * 0.74f, r * 0.74f);
            return;
        }
        float at = shape == Blade ? 0.24f : 0.45f;       // where it is widest
        float mx = x + dx * len * at, my = y + dy * len * at, tx = x + dx * len, ty = y + dy * len, h = wid * 0.5f;
        bool leftLit = dx >= -0.05f;
        out.tone(leftLit ? LeafLit : LeafShade);
        tri(x, y, mx - rx * h, my - ry * h, tx, ty);
        out.tone(leftLit ? LeafShade : LeafLit);
        tri(x, y, tx, ty, mx + rx * h, my + ry * h);
    }

    // What the tips carry, `r` big.
    void tip(float x, float y, float ang, float r, unsigned int node) {
        if (r < px * 0.7f) return;
        switch (s.tip) {
        case Bulb:
            out.tone(Accent);
            oval(x, y, r, r);
            out.tone(AccentLit);
            oval(x - r * 0.30f, y + r * 0.30f, r * 0.38f, r * 0.38f);
            break;
        case Flower: {
            int n = 5 + (int)(s.id % 3u);
            out.tone(Accent);
            for (int i = 0; i < n; i++) {
                float a = ang + 360.0f * (float)i / (float)n + rr(node, 90, 0.0f, 40.0f);
                oval(x + sinf(a * RAD) * r * 0.62f, y + cosf(a * RAD) * r * 0.62f, r * 0.30f, r * 0.50f, a);
            }
            out.tone(AccentLit);
            oval(x, y, r * 0.34f, r * 0.34f);
            break;
        }
        case Spike: {
            float dx = sinf(ang * RAD), dy = cosf(ang * RAD), w = r * 0.55f, l = r * 2.6f;
            out.tone(AccentLit);
            tri(x - dy * w, y + dx * w, x, y - r * 0.2f, x + dx * l, y + dy * l);
            out.tone(Accent);
            tri(x, y - r * 0.2f, x + dy * w, y - dx * w, x + dx * l, y + dy * l);
            break;
        }
        case Knob:
            out.tone(LeafLit);
            oval(x, y, r * 0.85f, r * 0.85f);
            break;
        case Polyp:
            out.tone(Accent);
            oval(x, y, r, r);
            out.tone(AccentLit);
            oval(x - r * 0.25f, y + r * 0.25f, r * 0.42f, r * 0.42f);
            break;
        default:
            break;
        }
    }

    // ---- Stalk: a stem, leaves up it, something at the top -------------------
    void stalk() {
        float lean = (rnd(1, 1) - 0.5f) * 2.0f * s.lean;
        float top = s.tip == NoTip ? 1.0f : 0.80f;
        float bend = (lean < 0.0f ? -1.0f : 1.0f) * s.droop * rr(1, 2, 0.5f, 1.2f) + sway(1.0f, 1);
        float len = H * top, w = H * s.girth;
        // The leaves first: the stem lies over where they join it.
        for (int k = 0; k < s.arms; k++) {
            float t = 0.14f + 0.62f * ((float)k + 0.5f) / (float)s.arms;
            At p = along(0.0f, 0.0f, lean, len, bend, t);
            float side = (k & 1) ? 1.0f : -1.0f;
            float ll = H * s.crown * (1.0f - 0.40f * t) * rr(10u + k, 3, 0.8f, 1.15f);
            float wide = ll * (s.leaf == Blade ? 0.22f : 0.44f);
            leaf(p.x, p.y, p.ang + side * (s.spread + rr(10u + k, 4, -8.0f, 8.0f)) + sway(0.8f, 10u + k), ll, wide, s.leaf);
            if (s.levels > 1)       // in pairs
                leaf(p.x, p.y, p.ang - side * (s.spread + rr(10u + k, 5, -8.0f, 8.0f)) + sway(0.8f, 20u + k),
                     ll * 0.92f, wide, s.leaf);
        }
        At e = limb(0.0f, 0.0f, lean, len, w, w * 0.6f, bend, Wood, Wood);
        tip(e.x, e.y, e.ang, H * (1.0f - top) * 0.85f, 2);
    }

    // ---- Fern: fronds arching out from one point -------------------------------
    void frond(float x, float y, float ang, float len, float bend) {
        if (s.levels <= 0) {
            // A solid blade, to a point.
            limb(x, y, ang, len, len * s.crown, 0.0f, bend, LeafShade, LeafLit);
            return;
        }
        // Leaflets down both sides, longest a third of the way out.
        int pairs = (int)clampf(len / px / 5.0f, 3.0f, (float)s.levels);
        for (int j = 0; j < pairs; j++) {
            float t = ((float)j + 1.0f) / ((float)pairs + 1.0f);
            At p = along(x, y, ang, len, bend, t);
            float ll = len * s.crown * sinf(PI * (0.14f + 0.80f * t));
            float wide = ll * 0.36f * std::min(2.2f, (float)s.levels / (float)pairs);      // (fewer: wider)
            float fwd = 64.0f - 30.0f * t;
            leaf(p.x, p.y, p.ang - fwd, ll, wide, s.leaf);
            leaf(p.x, p.y, p.ang + fwd, ll, wide, s.leaf);
        }
        float w = H * s.girth * 0.5f;
        limb(x, y, ang, len, w, w * 0.3f, bend, LeafShade, LeafShade);
    }
    void fronds(float x, float y, float ang, float len, unsigned int node0) {
        int n = s.arms;
        // The outermost first, so the middle of the fan lies on top.
        for (int o = 0; o < n; o++) {
            int k = (o & 1) ? n - 1 - o / 2 : o / 2;
            float f = n > 1 ? (float)k / (float)(n - 1) * 2.0f - 1.0f : 0.0f;       // -1 .. 1 across the fan
            float side = fabsf(f) < 0.05f ? (rnd(node0 + k, 2) < 0.5f ? -1.0f : 1.0f) : (f < 0.0f ? -1.0f : 1.0f);
            float a = ang + f * s.spread + rr(node0 + k, 1, -7.0f, 7.0f);
            float bend = side * s.droop * rr(node0 + k, 3, 0.7f, 1.2f) * (0.40f + 0.60f * fabsf(f)) + sway(1.5f, node0 + k);
            float l = len * rr(node0 + k, 4, 0.82f, 1.1f) * (1.0f - 0.16f * fabsf(f));
            frond(x, y, a, l, bend);
        }
    }
    void fern() {
        float lean = (rnd(1, 1) - 0.5f) * 2.0f * s.lean;
        if (!s.tall) {
            fronds(0.0f, 0.0f, lean, H * 1.08f, 10);
            return;
        }
        // A palm: the fan on a trunk.
        float trunk = H * s.bare, w = H * s.girth;
        float bend = -lean * rr(1, 2, 0.4f, 1.6f) + sway(0.3f, 1);
        At e = along(0.0f, 0.0f, lean, trunk, bend, 1.0f);
        if (part != Stem) fronds(e.x, e.y, e.ang, (H - trunk) * 1.25f, 10);
        stem = true;
        limb(0.0f, 0.0f, lean, trunk, w, w * 0.7f, bend, Wood, WoodLit);
        stem = false;
        if (s.tip != NoTip) {
            float r = H * 0.022f;
            for (int i = 0; i < 3; i++)
                tip(e.x + ((float)i - 1.0f) * r * 1.5f, e.y - r * (i == 1 ? 1.9f : 1.2f), 0.0f, r, 60u + i);
        }
    }

    // ---- Canopy: a trunk that forks, leaves at the ends ---------------------
    // (Three passes, so the leaf masses read as one crown: the limbs, then
    // every clump's shaded disc, then every lit one.)
    void foliage(int pass, const At& e, unsigned int node, float k) {
        float R = H * s.crown * 0.5f * k * rr(node, 7, 0.8f, 1.15f);
        if (s.leaf == Bare) {
            if (pass == 2 && s.tip != NoTip && rnd(node, 8) < s.accent) tip(e.x, e.y, e.ang, R * 0.17f, node);
            return;
        }
        if (s.leaf == Fan) {
            if (pass != 2) return;
            int n = 5 + (int)(rnd(node, 9) * 3.0f);
            for (int i = 0; i < n; i++) {
                float a = e.ang + ((float)i / (float)(n - 1) * 2.0f - 1.0f) * 88.0f;
                float l = R * 1.5f * rr(node + 3u * i, 10, 0.8f, 1.15f);
                leaf(e.x, e.y, a, l, l * 0.24f, Blade);
            }
            return;
        }
        float rx = s.leaf == Flat ? R * 1.75f : R, ry = s.leaf == Flat ? R * 0.58f : R;
        if (pass == 1) {
            out.tone(LeafShade);
            oval(e.x + rx * 0.08f, e.y - ry * 0.16f, rx, ry);
            if (s.leaf == Drip) {
                // Strands hanging from the clump.
                int n = 3 + (int)(rnd(node, 11) * 3.0f);
                for (int i = 0; i < n; i++) {
                    float x = e.x + ((float)i / (float)(n - 1) * 2.0f - 1.0f) * rx * 0.78f;
                    float l = R * rr(node + 5u * i, 12, 0.9f, 2.1f);
                    limb(x, e.y - ry * 0.5f, 180.0f, l, R * 0.11f, 0.0f, sway(4.0f, node + i), LeafShade, LeafShade);
                }
            }
        } else if (pass == 2) {
            out.tone(LeafLit);
            oval(e.x - rx * 0.12f, e.y + ry * 0.14f, rx * 0.80f, ry * 0.80f);
            if (s.tip != NoTip && rnd(node, 8) < s.accent)
                tip(e.x + rx * rr(node, 13, -0.5f, 0.5f), e.y - ry * rr(node, 14, 0.1f, 0.5f), 0.0f, R * 0.15f, node);
        }
    }
    void branch(int pass, float x, float y, float ang, float len, float w, int level, unsigned int node) {
        float side = ang >= 0.0f ? 1.0f : -1.0f;
        float bend = level == 0 ? rr(node, 1, -10.0f, 10.0f) + sway(0.25f, node)
                                : side * s.droop * rr(node, 1, 0.6f, 1.2f) + s.curl + rr(node, 2, -9.0f, 9.0f) +
                                  sway(0.5f + (float)level * 0.7f, node);
        float w1 = w * (level == 0 ? 0.62f : 0.55f);
        stem = level == 0;
        At e = pass == 0 ? limb(x, y, ang, len, w, w1, bend, Wood, WoodLit) : along(x, y, ang, len, bend, 1.0f);
        stem = false;
        if (part == Stem) return;       // (the trunk is all of the stem)
        bool last = level >= s.levels;
        // (A clump at the last fork too: it fills the middle of the crown.)
        if (pass > 0 && (last || level == s.levels - 1)) foliage(pass, e, node, last ? 1.0f : 0.85f);
        if (last) return;
        float next = level == 0 ? first : len * s.shrink;
        if (next < px * 1.2f) return;
        int kids = s.arms;
        if (kids == 3 && rnd(node, 3) < 0.35f) kids = 2;
        for (int k = 0; k < kids; k++) {
            unsigned int child = node * 4u + (unsigned int)k + 1u;
            float f = kids > 1 ? (float)k - (float)(kids - 1) * 0.5f : 0.0f;         // ..., -0.5, 0.5, ...
            float a = e.ang + f * s.spread * rr(child, 4, 0.8f, 1.25f) + rr(child, 5, -6.0f, 6.0f);
            branch(pass, e.x, e.y, a, next * rr(child, 6, 0.85f, 1.12f), w1, level + 1, child);
        }
    }
    void canopy() {
        // The limbs' lengths, so the whole comes out about H tall.
        float trunk = H * (s.levels > 0 ? s.bare : 1.0f - s.crown * 0.5f);
        float sum = 0.0f, l = 1.0f;
        for (int k = 1; k <= s.levels; k++) {
            sum += l * cosf(clampf(s.spread * 0.5f, 0.0f, 70.0f) * RAD);
            l *= s.shrink;
        }
        first = sum > 0.0f ? (H * (1.0f - s.crown * 0.4f) - trunk) / sum : 0.0f;
        float lean = (rnd(1, 1) - 0.5f) * 2.0f * s.lean;
        for (int pass = 0; pass < (part == Stem ? 1 : 3); pass++) branch(pass, 0.0f, 0.0f, lean, trunk, H * s.girth, 0, 1);
    }

    // ---- Spire: one leader, tiers round it ---------------------------------
    void spire() {
        float lean = (rnd(1, 1) - 0.5f) * 2.0f * s.lean, bend = rr(1, 2, -6.0f, 6.0f) + sway(0.6f, 1);
        float len = H * (s.tip == NoTip ? 0.97f : 0.90f), w = H * s.girth;
        if (part == Stem) {             // the trunk below the lowest tier
            stem = true;
            limb(0.0f, 0.0f, lean, len * s.bare, w, mixf(w, w * 0.25f, s.bare), bend * s.bare, Wood, WoodLit);
            stem = false;
            return;
        }
        limb(0.0f, 0.0f, lean, len, w, w * 0.25f, bend, Wood, WoodLit);
        int n = s.arms;
        float span = 1.0f - s.bare;
        // From the bottom: each tier lies over the one below.
        for (int i = 0; i < n; i++) {
            float t0 = s.bare + span * (float)i / (float)n;
            float th = span / (float)n * (s.leaf == Beads ? 1.05f : 1.8f);
            At c = along(0.0f, 0.0f, lean, len, bend, t0);
            At top = along(0.0f, 0.0f, lean, len, bend, std::min(t0 + th, 1.03f));
            float hw = H * (s.crown * powf(1.0f - (float)i / (float)n, 0.85f) * rr(20u + i, 1, 0.88f, 1.1f) + 0.02f);
            if (s.leaf == Beads) {
                float cx = (c.x + top.x) * 0.5f, cy = (c.y + top.y) * 0.5f, ry = (top.y - c.y) * 0.5f;
                out.tone(LeafShade);
                oval(cx, cy, hw, ry);
                out.tone(LeafLit);
                oval(cx - hw * 0.14f, cy + ry * 0.16f, hw * 0.76f, ry * 0.72f);
                continue;
            }
            float hang = tanf(clampf(s.droop, -35.0f, 50.0f) * RAD) * hw;
            float lx = c.x - hw, rx = c.x + hw, ey = c.y - hang;
            out.tone(LeafLit);
            tri(top.x, top.y, lx, ey, c.x, c.y);
            out.tone(LeafShade);
            tri(top.x, top.y, c.x, c.y, rx, ey);
            // A toothed hem.
            int teeth = hw / (float)(s.levels + 1) < px * 2.0f ? 0 : s.levels;
            float drop = hw * 0.26f;
            for (int j = 0; j < teeth; j++) {
                float u0 = (float)j / (float)teeth, u1 = (float)(j + 1) / (float)teeth, um = (u0 + u1) * 0.5f;
                out.tone(LeafLit);
                tri(mixf(lx, c.x, u0), mixf(ey, c.y, u0), mixf(lx, c.x, um) - drop * 0.3f, mixf(ey, c.y, um) - drop,
                    mixf(lx, c.x, u1), mixf(ey, c.y, u1));
                out.tone(LeafShade);
                tri(mixf(rx, c.x, u0), mixf(ey, c.y, u0), mixf(rx, c.x, u1), mixf(ey, c.y, u1),
                    mixf(rx, c.x, um) + drop * 0.3f, mixf(ey, c.y, um) - drop);
            }
        }
        if (s.tip != NoTip) {
            At e = along(0.0f, 0.0f, lean, len, bend, 1.0f);
            tip(e.x, e.y + H * 0.05f, e.ang, H * 0.05f, 3);
        }
    }

    // ---- Cactus: thick stems ---------------------------------------------------
    void bloom(const At& e, float r, unsigned int node) {
        if (s.tip != NoTip && rnd(node, 30) < s.accent) tip(e.x, e.y + r * 0.4f, e.ang, r, node);
    }
    void pad(float x, float y, float ang, float len, int level, unsigned int node) {
        if (len < px * 2.0f) return;
        float dx = sinf(ang * RAD), dy = cosf(ang * RAD);
        float cx = x + dx * len * 0.5f, cy = y + dy * len * 0.5f, rx = len * 0.37f, ry = len * 0.53f;
        out.tone(LeafShade);
        oval(cx, cy, rx, ry, ang);
        out.tone(LeafLit);
        oval(cx - dy * rx * 0.20f + dx * ry * 0.08f, cy + dx * rx * 0.20f + dy * ry * 0.08f, rx * 0.70f, ry * 0.84f, ang);
        if (level >= s.levels) {
            bloom(At{x + dx * len, y + dy * len, ang}, len * 0.12f, node);
            return;
        }
        int kids = 1 + (int)(rnd(node, 1) * (float)s.arms * 0.999f);
        for (int k = 0; k < kids; k++) {
            unsigned int child = node * 4u + (unsigned int)k + 1u;
            float f = kids > 1 ? (float)k / (float)(kids - 1) * 2.0f - 1.0f : rr(child, 2, -0.7f, 0.7f);
            float a = ang + f * s.spread + rr(child, 3, -10.0f, 10.0f) + sway(0.4f * (float)(level + 1), child);
            // It grows from the rim of this one.
            float off = a - ang, ox = sinf(off * RAD) * rx * 0.85f, oy = cosf(off * RAD) * ry * 0.85f;
            pad(cx + oy * dx + ox * dy, cy + oy * dy - ox * dx, a, len * s.shrink * rr(child, 4, 0.85f, 1.1f), level + 1, child);
        }
    }
    void cactus() {
        float lean = (rnd(1, 1) - 0.5f) * 2.0f * s.lean;
        if (s.leaf == Barrel) {
            // A fat ribbed body, a flower on top.
            float rx = H * s.crown, ry = H * 0.5f;
            out.tone(LeafShade);
            oval(0.0f, ry, rx, ry);
            out.tone(LeafLit);
            int ribs = s.arms;
            for (int i = 0; i < ribs; i++) {
                float u = ((float)i + 0.5f) / (float)ribs * 1.6f - 1.0f;       // across the body, more on the lit side
                float k = sqrtf(std::max(0.0f, 1.0f - u * u));
                oval(u * rx * 0.92f, ry, rx * 0.13f * (0.5f + 0.5f * k), ry * (0.25f + 0.70f * k));
            }
            bloom(At{0.0f, H * 0.96f, 0.0f}, H * 0.11f, 2);
            return;
        }
        if (s.leaf == Paddle) {
            // The first pad's length, so the stack comes out about H tall.
            float sum = 0.0f, l = 1.0f;
            for (int k = 0; k <= s.levels; k++) { sum += l * 0.88f; l *= s.shrink; }
            pad(0.0f, 0.0f, lean, H / sum, 0, 1);
            return;
        }
        // A column with arms that go out and turn up (all of it stem).
        stem = true;
        float w = H * s.girth, bend = rr(1, 2, -5.0f, 5.0f) + sway(0.2f, 1), len = H - w * 0.5f;
        float flip = rnd(1, 3) < 0.5f ? 1.0f : -1.0f;
        for (int k = 0; k < s.arms; k++) {
            float side = (k & 1) ? flip : -flip;
            float t = s.arms > 1 ? s.bare + (0.72f - s.bare) * (float)k / (float)(s.arms - 1) : rr(30u + k, 1, s.bare, 0.62f);
            At p = along(0.0f, 0.0f, lean, len, bend, t);
            float al = H * s.shrink * rr(30u + k, 2, 0.65f, 1.1f) * (1.15f - t), aw = w * 0.74f;
            At e = limb(p.x, p.y, p.ang + side * s.spread, al, aw, aw * 0.92f, -side * s.spread + sway(0.4f, 30u + k),
                        LeafShade, LeafLit);
            cap(e, aw * 0.92f, LeafShade, LeafLit);
            bloom(e, aw * 0.40f, 30u + k);
        }
        At e = limb(0.0f, 0.0f, lean, len, w, w * 0.9f, bend, LeafShade, LeafLit);
        cap(e, w * 0.9f, LeafShade, LeafLit);
        if (w > px * 7.0f) {            // ribs: a groove down the lit face, a ridge down the shaded one
            float rx = cosf(lean * RAD), ry = -sinf(lean * RAD);
            limb(-rx * w * 0.25f, -ry * w * 0.25f, lean, len * 0.97f, w * 0.07f, w * 0.06f, bend, LeafShade, LeafShade);
            limb(rx * w * 0.24f, ry * w * 0.24f, lean, len * 0.97f, w * 0.09f, w * 0.07f, bend, LeafLit, LeafLit);
        }
        bloom(e, w * 0.42f, 2);
        stem = false;
    }

    // ---- Coral: bare forking limbs ---------------------------------------------
    void fork(float x, float y, float ang, float len, float w, int level, unsigned int node) {
        bool woody = s.leaf == Bare;
        Tone shade = woody ? Wood : LeafShade, lit = woody ? WoodLit : LeafLit;
        float next = len * s.shrink;
        bool last = level >= s.levels || next < px * 1.5f;
        float bend = s.curl * (1.0f + 0.5f * (float)level) + (ang >= 0.0f ? 1.0f : -1.0f) * s.droop +
                     rr(node, 1, -12.0f, 12.0f) + sway(0.4f + (float)level * 0.6f, node);
        float w1 = last && s.tip == NoTip ? 0.0f : w * 0.72f;
        stem = level == 0;
        if (!woody && w > px * 3.0f) {              // a rounded joint
            out.tone(shade);
            oval(x, y, w * 0.5f, w * 0.5f);
        }
        At e = limb(x, y, ang, len, w, w1, bend, shade, lit);
        stem = false;
        if (part == Stem) return;
        if (last) {
            tip(e.x, e.y, e.ang, w * 0.95f, node);
            return;
        }
        int kids = s.arms;
        if (kids == 3 && rnd(node, 3) < 0.4f) kids = 2;
        for (int k = 0; k < kids; k++) {
            unsigned int child = node * 4u + (unsigned int)k + 1u;
            float f = kids > 1 ? (float)k - (float)(kids - 1) * 0.5f : 0.0f;
            float a = e.ang + f * s.spread * rr(child, 4, 0.75f, 1.25f) + rr(child, 5, -7.0f, 7.0f);
            fork(e.x, e.y, a, next * rr(child, 6, 0.82f, 1.15f), w1, level + 1, child);
        }
    }
    void coral() {
        float sum = 0.0f, l = 1.0f;
        for (int k = 0; k <= s.levels; k++) {
            sum += l * (k == 0 ? 1.0f : cosf(clampf(s.spread * 0.5f, 0.0f, 70.0f) * RAD));
            l *= s.shrink;
        }
        float lean = (rnd(1, 1) - 0.5f) * 2.0f * s.lean;
        fork(0.0f, 0.0f, lean, H / sum, H * s.girth, 0, 1);
    }

    // ---- Cap: a stem and a cap ---------------------------------------------------
    void capShape(float x, float y, float rot, float W, float capH, float k, float du, float dv) {
        float c = cosf(rot * RAD), sn = sinf(rot * RAD);
        float cx = x + du * c + dv * sn, cy = y - du * sn + dv * c;       // (du across the cap, dv up it)
        float rx = W * 0.5f * k, ry = capH * k;
        if (s.leaf == Cone) {
            float p[6] = {cx - rx * c, cy + rx * sn, cx + rx * c, cy - rx * sn, cx + ry * sn, cy + ry * c};
            if (rx > px * 0.6f) emit(p, 3);
        } else if (s.leaf == Bell) {
            arc(cx, cy, rx, ry, rot, -28.0f, 208.0f);
        } else {
            arc(cx, cy, rx, ry, rot, 0.0f, 180.0f);
        }
    }
    void capOn(const At& p, float W, unsigned int node) {
        float capH = W * (s.leaf == Disc ? 0.20f : s.leaf == Cone ? 0.85f : s.leaf == Bell ? 0.72f : 0.46f);
        if (s.leaf != Bell) {                   // the underside
            out.tone(Wood);
            oval(p.x, p.y, W * 0.47f, W * 0.085f, p.ang);
        }
        out.tone(LeafShade);
        capShape(p.x, p.y, p.ang, W, capH, 1.0f, 0.0f, 0.0f);
        out.tone(LeafLit);
        capShape(p.x, p.y, p.ang, W, capH, 0.76f, -W * 0.07f, capH * 0.12f);
        if (s.tip == NoTip || W < px * 8.0f) return;
        // Spots, in the crystal colour.
        int spots = 2 + (int)(rnd(node, 40) * 2.99f);
        float c = cosf(p.ang * RAD), sn = sinf(p.ang * RAD);
        out.tone(s.tip == Polyp ? AccentLit : Accent);
        for (int i = 0; i < spots; i++) {
            float a = (30.0f + 120.0f * ((float)i + rnd(node + i, 41)) / (float)spots) * RAD, q = rr(node + i, 42, 0.45f, 0.72f);
            float u = cosf(a) * W * 0.5f * q, v = sinf(a) * capH * q;
            float r = W * rr(node + i, 43, 0.045f, 0.075f) * (s.tall ? 0.65f : 1.0f);
            oval(p.x + u * c + v * sn, p.y - u * sn + v * c, r, r);
        }
    }
    void mushroom(float x, float y, float lean, float h, unsigned int node) {
        float W = h * s.crown;
        float capH = W * (s.leaf == Disc ? 0.20f : s.leaf == Cone ? 0.85f : s.leaf == Bell ? 0.72f : 0.46f);
        float tall = std::max(h * 0.25f, h - capH * (s.leaf == Bell ? 0.60f : 1.0f));
        float w = h * s.girth, bend = -lean * 0.7f + sway(0.7f, node);
        // The stem (bare as far as its lowest cap), then the caps: lesser ones
        // down the stem, the lowest and widest first.
        float low = 1.0f - 0.26f * (float)(s.levels - 1);
        At e = limb(x, y, lean, tall, w, w * 0.72f, bend, Wood, WoodLit);
        stem = true;
        limb(x, y, lean, tall * low, w, mixf(w, w * 0.72f, low), bend * low, Wood, WoodLit);
        stem = false;
        if (part == Stem) return;
        for (int j = s.levels - 1; j >= 1; j--) {
            At p = along(x, y, lean, tall, bend, 1.0f - 0.26f * (float)j);
            capOn(p, W * (1.0f + 0.16f * (float)j), node + 7u * j);
        }
        capOn(e, W, node);
    }
    void capFamily() {
        // The lesser ones first: the tallest stands in front.
        for (int k = s.arms - 1; k >= 0; k--) {
            float side = (k & 1) ? 1.0f : -1.0f;
            float h = H * (k == 0 ? 1.0f : rr(40u + k, 1, 0.42f, 0.72f));
            float x0 = k == 0 ? 0.0f : side * H * s.girth * rr(40u + k, 2, 1.0f, 2.2f);
            float lean = k == 0 ? (rnd(1, 1) - 0.5f) * 2.0f * s.lean : side * rr(40u + k, 3, 8.0f, 24.0f);
            mushroom(x0, 0.0f, lean, h, 40u + k);
        }
    }
};

// ---- The recipes ----------------------------------------------------------------

// Planet::archetype.
enum { TEMPERATE = 0, DESERT = 1, ICE = 2, VOLCANIC = 3, JUNGLE = 4, EXOTIC = 5, BARREN = 6 };

// How likely each family is, by the kind of world: its low plants, its trees.
//                                      Stalk  Fern  Canopy Spire Cactus Coral  Cap
const float kLow[6][FAMILIES] = {
    /* temperate */                    {4.0f, 3.0f, 2.0f, 0.5f, 0.0f, 0.0f, 1.5f},
    /* desert    */                    {1.5f, 1.5f, 0.5f, 0.0f, 4.0f, 1.5f, 0.0f},
    /* ice       */                    {2.0f, 1.0f, 0.0f, 2.0f, 0.0f, 2.5f, 1.0f},
    /* volcanic  */                    {1.0f, 0.5f, 0.0f, 0.0f, 1.5f, 3.5f, 1.5f},
    /* jungle    */                    {2.5f, 4.0f, 1.0f, 0.0f, 0.0f, 0.5f, 3.0f},
    /* exotic    */                    {2.0f, 2.0f, 1.0f, 1.0f, 1.5f, 2.5f, 2.5f},
};
const float kTall[6][FAMILIES] = {
    /* temperate */                    {0.0f, 0.6f, 4.0f, 3.0f, 0.0f, 0.0f, 0.3f},
    /* desert    */                    {0.0f, 1.2f, 1.0f, 0.0f, 4.0f, 0.8f, 0.0f},
    /* ice       */                    {0.0f, 0.0f, 0.6f, 4.0f, 0.0f, 2.0f, 0.4f},
    /* volcanic  */                    {0.0f, 0.0f, 1.5f, 0.5f, 0.8f, 3.0f, 1.0f},
    /* jungle    */                    {0.0f, 3.0f, 3.5f, 0.3f, 0.0f, 0.3f, 2.2f},
    /* exotic    */                    {0.0f, 1.5f, 2.0f, 1.5f, 1.2f, 2.5f, 2.5f},
};

Species recipe(Rng& r, int arch, Family f, bool tall) {
    const bool dry = arch == DESERT, cold = arch == ICE, burnt = arch == VOLCANIC, lush = arch == JUNGLE, odd = arch == EXOTIC;
    Species s;
    s.family = f;
    s.tall = tall;
    s.id = r.next() >> 8;
    s.hue = odd ? r.range(-40.0f, 40.0f) : r.range(-10.0f, 10.0f);
    s.value = tall ? r.range(0.74f, 0.92f) : r.range(0.92f, 1.10f);
    s.wood = r.range(0.38f, 0.55f);
    s.tip = NoTip;
    s.accent = 0.0f;
    float big = lush ? 1.18f : (dry || burnt ? 0.85f : (cold ? 0.9f : 1.0f));      // how well things grow here
    switch (f) {
    case Stalk: {
        s.sizeMin = 20.0f * big; s.sizeMax = 37.0f * big;
        s.levels = r.chance(0.35f) ? 2 : 1;
        s.arms = r.irange(2, 5);
        s.spread = r.range(35.0f, 70.0f);
        s.girth = r.range(0.060f, 0.090f);
        s.droop = r.range(0.0f, 24.0f);
        s.lean = r.range(4.0f, 12.0f);
        s.crown = r.range(0.28f, 0.48f);
        const float leaves[3] = {dry || cold ? 3.0f : 1.0f, 1.5f, dry || cold ? 0.0f : 1.0f};
        s.leaf = (Leaf)r.pick(leaves, 3);                    // Blade, Oval, Round
        const float tips[4] = {0.4f, 3.0f, 3.0f, 2.0f};      // NoTip, Bulb, Flower, Spike
        s.tip = (Tip)r.pick(tips, 4);
        s.accent = 1.0f;
        s.sway = 3.0f;
        break;
    }
    case Fern:
        if (!tall) {
            s.sizeMin = 18.0f * big; s.sizeMax = 36.0f * big;
            s.arms = r.irange(4, 8);
            s.spread = r.range(48.0f, 78.0f);
            s.droop = lush ? r.range(45.0f, 85.0f) : r.range(22.0f, 65.0f);
            // (Where it is dry or cold: a rosette of solid blades.)
            s.levels = dry || cold || burnt || r.chance(0.15f) ? 0 : r.irange(5, 10);
            s.crown = s.levels ? r.range(0.16f, 0.28f) : r.range(0.11f, 0.20f);
            s.leaf = r.chance(0.6f) ? Blade : Oval;
            s.girth = 0.035f;
            s.sway = 4.0f;
        } else {
            s.sizeMin = 120.0f * big; s.sizeMax = 200.0f * big;
            s.bare = r.range(0.58f, 0.74f);
            s.arms = r.irange(6, 10);
            s.spread = r.range(62.0f, 92.0f);
            s.droop = r.range(70.0f, 125.0f);
            s.levels = odd && r.chance(0.4f) ? 0 : r.irange(7, 11);
            s.crown = s.levels ? r.range(0.14f, 0.22f) : r.range(0.09f, 0.15f);
            s.leaf = Blade;
            s.girth = r.range(0.035f, 0.055f);
            s.lean = r.range(3.0f, 12.0f);
            if (r.chance(0.5f)) { s.tip = Bulb; s.accent = 1.0f; }
            s.sway = 3.0f;
        }
        break;
    case Canopy:
        if (!tall) {
            s.sizeMin = 22.0f * big; s.sizeMax = 40.0f * big;
            s.levels = r.irange(1, 2);
            s.arms = r.irange(2, 3);
            s.spread = r.range(35.0f, 60.0f);
            s.shrink = r.range(0.62f, 0.75f);
            s.bare = r.range(0.14f, 0.26f);
            s.girth = r.range(0.050f, 0.080f);
            s.crown = r.range(0.42f, 0.62f);
            const float leaves[3] = {burnt ? 0.5f : 3.0f, 1.5f, burnt || cold ? 2.0f : 0.0f};
            static const Leaf kinds[3] = {Puff, Fan, Bare};
            s.leaf = kinds[r.pick(leaves, 3)];
            if (r.chance(0.6f)) { s.tip = r.chance(0.5f) ? Bulb : Flower; s.accent = r.range(0.35f, 0.75f); }
            s.sway = 2.5f;
        } else {
            s.sizeMin = 130.0f * big; s.sizeMax = 220.0f * big;
            s.levels = r.irange(2, 3);
            s.arms = r.chance(0.45f) ? 3 : 2;
            s.spread = s.arms == 3 ? r.range(26.0f, 40.0f) : r.range(38.0f, 62.0f);
            s.shrink = r.range(0.62f, 0.76f);
            s.bare = r.range(0.28f, 0.50f);
            s.girth = r.range(0.045f, 0.075f);
            s.droop = lush ? r.range(8.0f, 30.0f) : r.range(-8.0f, 14.0f);
            s.crown = r.range(0.26f, 0.40f);
            //                          Puff  Flat  Fan   Drip  Bare
            const float byWorld[6][5] = {{4.0f, 1.0f, 0.6f, 0.4f, 0.0f},      // temperate
                                         {0.5f, 3.0f, 1.0f, 0.0f, 2.0f},      // desert
                                         {1.0f, 0.0f, 0.5f, 0.0f, 3.0f},      // ice
                                         {0.0f, 0.3f, 0.3f, 0.0f, 4.0f},      // volcanic
                                         {2.0f, 1.5f, 0.5f, 3.0f, 0.0f},      // jungle
                                         {2.0f, 2.0f, 2.0f, 2.0f, 1.5f}};     // exotic
            static const Leaf kinds[5] = {Puff, Flat, Fan, Drip, Bare};
            s.leaf = kinds[r.pick(byWorld[arch], 5)];
            if (s.leaf == Bare) s.levels = 3;
            if (r.chance(0.5f)) { s.tip = Bulb; s.accent = r.range(0.15f, 0.40f); }
            s.curl = odd ? r.range(-12.0f, 12.0f) : 0.0f;
            s.lean = r.range(2.0f, 7.0f);
            s.sway = 1.6f;
        }
        break;
    case Spire:
        if (!tall) {
            s.sizeMin = 18.0f * big; s.sizeMax = 34.0f * big;
            s.arms = r.irange(3, 5);
            s.crown = r.range(0.20f, 0.32f);
            s.bare = r.range(0.05f, 0.15f);
            s.levels = r.irange(0, 2);
            s.girth = 0.05f;
        } else {
            s.sizeMin = 130.0f * big; s.sizeMax = 230.0f * big;
            s.arms = r.irange(4, 8);
            s.crown = r.range(0.13f, 0.24f);
            s.bare = r.range(0.08f, 0.26f);
            s.levels = r.irange(1, 3);
            s.girth = r.range(0.035f, 0.055f);
        }
        s.droop = r.range(-12.0f, 30.0f);
        s.leaf = odd && r.chance(0.5f) ? Beads : Skirt;
        s.lean = r.range(1.0f, 5.0f);
        if (odd && r.chance(0.5f)) { s.tip = Bulb; s.accent = 1.0f; }
        s.sway = 1.5f;
        break;
    case Cactus: {
        const float bodies[3] = {tall ? 4.0f : 2.0f, tall ? 1.5f : 3.0f, tall ? 0.0f : 3.0f};
        static const Leaf kinds[3] = {Column, Paddle, Barrel};
        s.leaf = kinds[r.pick(bodies, 3)];
        if (s.leaf == Column) {
            s.sizeMin = tall ? 90.0f : 24.0f; s.sizeMax = tall ? 170.0f : 42.0f;
            s.girth = tall ? r.range(0.11f, 0.17f) : r.range(0.20f, 0.30f);
            s.arms = tall ? r.irange(1, 4) : r.irange(0, 2);
            s.spread = r.range(72.0f, 95.0f);
            s.shrink = r.range(0.32f, 0.55f);
            s.bare = r.range(0.28f, 0.48f);
        } else if (s.leaf == Paddle) {
            s.sizeMin = tall ? 80.0f : 22.0f; s.sizeMax = tall ? 150.0f : 40.0f;
            s.levels = tall ? r.irange(3, 4) : r.irange(1, 2);
            s.arms = tall ? r.irange(2, 3) : r.irange(1, 2);
            s.spread = r.range(40.0f, 72.0f);
            s.shrink = r.range(0.64f, 0.80f);
        } else {
            s.sizeMin = 14.0f; s.sizeMax = 26.0f;
            s.crown = r.range(0.36f, 0.48f);
            s.arms = r.irange(2, 4);
        }
        if (r.chance(0.65f)) { s.tip = Flower; s.accent = r.range(0.5f, 1.0f); }
        s.lean = r.range(0.0f, 5.0f);
        s.sway = 0.6f;
        break;
    }
    case Coral: {
        bool woody = dry || cold || (burnt && r.chance(0.6f)) || (!odd && !lush && r.chance(0.5f));
        s.sizeMin = tall ? 90.0f * big : 18.0f * big; s.sizeMax = tall ? 180.0f * big : 36.0f * big;
        s.levels = tall ? r.irange(3, 4) : r.irange(2, 3);
        s.arms = r.chance(0.28f) ? 3 : 2;
        s.spread = r.range(30.0f, 58.0f);
        s.shrink = r.range(0.66f, 0.80f);
        s.girth = woody ? (tall ? r.range(0.045f, 0.065f) : r.range(0.055f, 0.080f))
                        : (tall ? r.range(0.070f, 0.110f) : r.range(0.100f, 0.160f));
        s.droop = r.range(-6.0f, 10.0f);
        s.curl = odd ? r.range(-22.0f, 22.0f) : r.range(-6.0f, 6.0f);
        s.leaf = woody ? Bare : Round;
        if (!woody) {
            s.tip = r.chance(0.55f) ? Knob : Polyp;
            s.accent = 1.0f;
        } else if (r.chance(0.3f)) {
            s.tip = Bulb;       // a thorn bush in berry
            s.accent = 1.0f;
        }
        s.lean = r.range(2.0f, 8.0f);
        s.sway = woody ? 1.2f : 2.0f;
        break;
    }
    default: {      // Cap
        const float shapes[4] = {3.0f, 2.0f, 1.5f, 1.5f};
        static const Leaf kinds[4] = {Dome, Disc, Cone, Bell};
        s.leaf = kinds[r.pick(shapes, 4)];
        s.sizeMin = tall ? 90.0f * big : 14.0f * big; s.sizeMax = tall ? 200.0f * big : 32.0f * big;
        s.arms = tall ? r.irange(1, 2) : r.irange(1, 3);
        float wide = tall ? 0.62f : 1.0f;
        s.crown = wide * (s.leaf == Dome ? r.range(0.60f, 1.00f) : s.leaf == Disc ? r.range(0.80f, 1.25f)
                        : s.leaf == Cone ? r.range(0.40f, 0.60f) : r.range(0.45f, 0.70f));
        s.girth = tall ? r.range(0.060f, 0.100f) : r.range(0.080f, 0.140f);
        s.levels = r.chance(0.22f) ? r.irange(2, 3) : 1;
        if (r.chance(0.6f)) { s.tip = r.chance(0.5f) ? Polyp : Bulb; s.accent = 1.0f; }
        s.lean = r.range(3.0f, 12.0f);
        s.wood = r.range(0.95f, 1.30f);         // a pale stem
        s.sway = 1.2f;
        break;
    }
    }
    return s;
}

}  // namespace

int Species::carbon(float size) const {
    if (!tall) return size < mixf(sizeMin, sizeMax, 0.35f) ? 2 : 3;
    return (int)clampf(size / 22.0f + 1.0f, 5.0f, 12.0f);
}

float Species::toughness(float size) const { return tall ? 1.0f + size / 260.0f : 0.55f; }

float Species::halfWidth() const {
    float w = 0.5f;
    switch (family) {
    case Stalk:  w = 0.15f + crown * 0.85f; break;
    case Fern:   w = (tall ? (1.0f - bare) * 1.25f : 1.1f) * sinf(clampf(spread + droop * 0.4f, 0.0f, 90.0f) * RAD); break;
    case Canopy: w = 0.22f + crown * 0.6f + (float)levels * 0.10f; break;
    case Spire:  w = crown + 0.05f; break;
    case Cactus: w = leaf == Barrel ? crown : (leaf == Paddle ? 0.6f : girth + shrink * 0.8f); break;
    case Coral:  w = 0.6f; break;
    default:     w = crown * 0.55f + (float)arms * 0.1f; break;
    }
    return clampf(w, 0.2f, 1.0f);
}

Kit kit(unsigned int seed, int archetype) {
    Kit k;
    if (archetype < TEMPERATE || archetype >= BARREN) return k;      // nothing grows on bare rock
    Rng r(seed ^ 0x666c6f72u);
    // One or two low plants, of different families.
    k.low = r.chance(0.7f) ? 2 : 1;
    for (int i = 0; i < k.low; i++) {
        Family f = (Family)r.pick(kLow[archetype], FAMILIES);
        for (int tries = 0; tries < 6 && i > 0 && f == k.species[0].family; tries++)
            f = (Family)r.pick(kLow[archetype], FAMILIES);
        k.species[k.count++] = recipe(r, archetype, f, false);
    }
    // And most worlds have a tree of some kind.
    const float treeChance[6] = {1.0f, 0.9f, 0.8f, 0.6f, 1.0f, 0.9f};
    if (r.chance(treeChance[archetype])) {
        k.tall = k.count;
        k.species[k.count++] = recipe(r, archetype, (Family)r.pick(kTall[archetype], FAMILIES), true);
        switch (archetype) {
        case TEMPERATE: k.trees = r.range(0.5f, 0.9f); k.woods = r.range(0.22f, 0.42f); break;
        case DESERT:    k.trees = r.range(0.25f, 0.5f); break;
        case ICE:       k.trees = r.range(0.2f, 0.5f); k.woods = r.range(0.04f, 0.16f); break;
        case VOLCANIC:  k.trees = r.range(0.1f, 0.3f); break;
        case JUNGLE:    k.trees = r.range(0.8f, 1.2f); k.woods = r.range(0.55f, 0.80f); break;
        default:        k.trees = r.range(0.1f, 0.9f); k.woods = r.chance(0.5f) ? r.range(0.1f, 0.6f) : 0.0f; break;
        }
    }
    return k;
}

namespace {

void toHsv(const float c[3], float& h, float& s, float& v) {
    float mx = std::max(c[0], std::max(c[1], c[2])), mn = std::min(c[0], std::min(c[1], c[2])), d = mx - mn;
    v = mx;
    s = mx > 1e-6f ? d / mx : 0.0f;
    if (d < 1e-6f) { h = 0.0f; return; }
    if (mx == c[0])      h = 60.0f * std::fmod((c[1] - c[2]) / d, 6.0f);
    else if (mx == c[1]) h = 60.0f * ((c[2] - c[0]) / d + 2.0f);
    else                 h = 60.0f * ((c[0] - c[1]) / d + 4.0f);
    if (h < 0.0f) h += 360.0f;
}
void fromHsv(float c[3], float h, float s, float v) {
    h = std::fmod(std::fmod(h, 360.0f) + 360.0f, 360.0f) / 60.0f;
    float x = v * s * (1.0f - fabsf(std::fmod(h, 2.0f) - 1.0f)), ch = v * s, m = v - ch;
    float r = 0, g = 0, b = 0;
    if (h < 1)      { r = ch; g = x; }
    else if (h < 2) { r = x; g = ch; }
    else if (h < 3) { g = ch; b = x; }
    else if (h < 4) { g = x; b = ch; }
    else if (h < 5) { r = x; b = ch; }
    else            { r = ch; b = x; }
    c[0] = r + m; c[1] = g + m; c[2] = b + m;
}

}  // namespace

void tones(const Species& s, const float flora[3], const float mineral[3], float out[TONES][3]) {
    float h, sat, v;
    toHsv(flora, h, sat, v);
    fromHsv(out[LeafLit], h + s.hue, sat, clampf(v * s.value, 0.0f, 1.0f));
    for (int i = 0; i < 3; i++) out[LeafShade][i] = out[LeafLit][i] * 0.74f;
    // Wood: the same colour with most of the colour out of it, darker (or,
    // for a pale stem, lighter).
    float wv = clampf(v * s.value * s.wood, 0.0f, 1.0f);
    fromHsv(out[Wood], h + s.hue, sat * 0.45f, wv);
    fromHsv(out[WoodLit], h + s.hue, sat * 0.45f, clampf(wv * 1.3f, 0.0f, 1.0f));
    for (int i = 0; i < 3; i++) {
        out[Accent][i] = mineral[i];
        out[AccentLit][i] = mineral[i] + (1.0f - mineral[i]) * 0.55f;
    }
}

void draw(const Species& s, float size, float phase, float clock, float px, Canvas& out, Part part, float wind) {
    if (size <= 0.0f) return;
    unsigned int seed = (unsigned int)(fabsf(phase) * 10000.0f) * 2654435761u + s.id;
    Grow g{s, out, seed, size, clock, phase, px > 1e-4f ? px : 1e-4f, part, clampf(wind, -1.0f, 1.0f)};
    // The bigger the plant, the slower it moves: a tree at half the pace of
    // something knee high. By the species, not the plant (one growing must
    // not change pace), and in eighths, so the clock can wrap (SWAY_WRAP).
    g.pace = roundf(8.0f * clampf(sqrtf(60.0f / std::max(1.0f, 0.5f * (s.sizeMin + s.sizeMax))), 0.5f, 1.0f)) / 8.0f;
    switch (s.family) {
    case Stalk:  g.stalk(); break;
    case Fern:   g.fern(); break;
    case Canopy: g.canopy(); break;
    case Spire:  g.spire(); break;
    case Cactus: g.cactus(); break;
    case Coral:  g.coral(); break;
    default:     g.capFamily(); break;
    }
}

}  // namespace Flora
