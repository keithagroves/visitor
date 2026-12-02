#include "rooms.h"
#include "nearfield.h"
#include <cmath>
#include <algorithm>

namespace Rooms {
namespace {

using Room = Planet::Room;
constexpr float HW = Room::W * 0.5f, HH = Room::H * 0.5f, T = Room::WALL;

struct Rgb { float r, g, b; };
Rgb mul(Rgb c, float k) { return Rgb{c.r * k, c.g * k, c.b * k}; }
Rgb mixc(Rgb a, Rgb b, float t) { return Rgb{a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t}; }
// A player's colour (their hue, as their name tag has it).
Rgb ofHue(int hue, float sat, float lum) {
    float h = std::fmod((float)hue, 360.0f) / 60.0f;
    if (h < 0.0f) h += 6.0f;
    float c = (1.0f - std::fabs(2.0f * lum - 1.0f)) * sat;
    float x = c * (1.0f - std::fabs(std::fmod(h, 2.0f) - 1.0f));
    float m = lum - c * 0.5f;
    Rgb k = h < 1 ? Rgb{c, x, 0} : h < 2 ? Rgb{x, c, 0} : h < 3 ? Rgb{0, c, x} : h < 4 ? Rgb{0, x, c}
          : h < 5 ? Rgb{x, 0, c} : Rgb{c, 0, x};
    return Rgb{k.r + m, k.g + m, k.b + m};
}

// One room's drawing: points in its own frame (x along the floor, y up), put
// where the room is drawn (NearField::WALK_DROP below where it stands, like
// the figure and the dug space it sits in).
struct Pen {
    Renderer2D& r;
    const Planet& p;
    const Room& room;
    Vec2 drop;
    float alpha;                // (set as the drawing goes: the inside and the face fade against each other)
    Vec2 at(float x, float y) const { return p.center + room.unframe(Vec2(x, y)) - drop; }
    void fill(Rgb c, float a = 1.0f) const {
        r.fill(std::min(c.r, 1.0f), std::min(c.g, 1.0f), std::min(c.b, 1.0f), a * alpha);
    }
    void box(float x0, float y0, float x1, float y1) const {
        Vec2 a = at(x0, y0), b = at(x1, y0), c = at(x1, y1), d = at(x0, y1);
        r.quad(a.x, a.y, b.x, b.y, c.x, c.y, d.x, d.y);
    }
    void quad(float x0, float y0, float x1, float y1, float x2, float y2, float x3, float y3) const {
        Vec2 a = at(x0, y0), b = at(x1, y1), c = at(x2, y2), d = at(x3, y3);
        r.quad(a.x, a.y, b.x, b.y, c.x, c.y, d.x, d.y);
    }
    void line(float x0, float y0, float x1, float y1, float w) const {
        Vec2 a = at(x0, y0), b = at(x1, y1);
        r.line(a.x, a.y, b.x, b.y, w);
    }
    void disc(float x, float y, float rad, int seg = 18) const {
        Vec2 c = at(x, y);
        r.circle(c.x, c.y, rad, seg);
    }
};

}  // namespace

int bites(const Room& room, Vec2* out, int max) {
    // A grid of circles that just fill the box: their middles BITE in from
    // its outside (so they reach the outer faces and no further), close
    // enough together to leave nothing between them inside the walls.
    const int NX = 7, NY = 5;
    int n = 0;
    for (int j = 0; j < NY; j++)
        for (int i = 0; i < NX && n < max; i++) {
            float x = -HW + BITE + (Room::W - 2.0f * BITE) * (float)i / (NX - 1);
            float y = -HH + BITE + (Room::H - 2.0f * BITE) * (float)j / (NY - 1);
            out[n++] = room.unframe(Vec2(x, y));
        }
    return n;
}

int passage(const Room& lower, Vec2* out) {
    const float mid = (Room::HATCH_X0 + Room::HATCH_X1) * 0.5f;
    out[0] = lower.unframe(Vec2(mid - 9.0f, HH));
    out[1] = lower.unframe(Vec2(mid + 9.0f, HH));
    return 2;
}

float clear(const Planet& p, const Room& room) {
    // Points across the inside (within the walls), a few units apart.
    const float x0 = -HW + T + 3.0f, x1 = HW - T - 3.0f, y0 = -HH + T + 3.0f, y1 = HH - T - 3.0f;
    const int NX = 13, NY = 9;
    int open = 0;
    for (int j = 0; j < NY; j++)
        for (int i = 0; i < NX; i++) {
            Vec2 at = room.unframe(Vec2(x0 + (x1 - x0) * (float)i / (NX - 1), y0 + (y1 - y0) * (float)j / (NY - 1)));
            if (p.rockAt(p.center + at) <= 0.0f) open++;
        }
    return (float)open / (float)(NX * NY);
}

bool buried(const Planet& p, const Room& room) {
    for (int k = -1; k <= 1; k++) {
        Vec2 top = room.unframe(Vec2(k * HW, HH));
        float ground = p.surfaceRadius(atan2d(top.y, top.x));
        if (ground - top.length() < 6.0f) return false;
    }
    return true;
}

bool overlap(const Room& a, const Room& b) {
    Vec2 f = a.frame(b.local);
    return std::fabs(f.x) < Room::W - 1.0f && std::fabs(f.y) < Room::H - 1.0f;
}

Room beside(const Room& to, Vec2 near) {
    Vec2 f = to.frame(near);
    Room out;
    out.rot = to.rot;
    // Beside it if the aim is more to one side than above or below (in room
    // lengths), else on top of it or under it.
    Vec2 slot = std::fabs(f.x) / Room::W >= std::fabs(f.y) / Room::H ? Vec2(f.x < 0 ? -Room::W : Room::W, 0.0f)
                                                                       : Vec2(0.0f, f.y < 0 ? -Room::H : Room::H);
    out.local = to.unframe(slot);
    return out;
}

void draw(Renderer2D& r, const Planet& p, const View& v, Layer layer) {
    // The light the walls stand in: the hour's, lifted at night so a room can
    // still be found (like the posts). Inside, the lamp's.
    float lum = (v.light[0] + v.light[1] + v.light[2]) * (1.0f / 3.0f);
    float lift = lum < 0.46f && lum > 1e-4f ? 0.46f / lum : 1.0f;
    Rgb day{v.light[0] * lift, v.light[1] * lift, v.light[2] * lift};
    float night = 1.0f - std::clamp((lum - 0.30f) / 0.32f, 0.0f, 1.0f);

    for (const Room& room : p.rooms) {
        Vec2 world = p.center + room.local;
        if (std::fabs(world.x - v.focus.x) > v.reach + Room::REACH || std::fabs(world.y - v.focus.y) > v.reach + Room::REACH)
            continue;
        float alpha = room.buried ? v.below : v.alpha;
        if (alpha <= 0.01f) continue;
        Vec2 up(cosd(room.rot), sind(room.rot));
        // Its inside shows as far as it is open to the eye (Room::open: to
        // whoever is in it, or in a module joined to it); the rest of the
        // way, its outer face, drawn over whoever is in there.
        float inside = std::clamp(room.open, 0.0f, 1.0f);
        Pen pen{r, p, room, up * NearField::WALK_DROP, alpha};
        // Under the ground there is no daylight: the walls are seen by the
        // lamp (the dark pass does the rest).
        Rgb sun = room.buried ? Rgb{0.80f, 0.76f, 0.70f} : day;
        auto lit = [&](Rgb c) { return Rgb{c.r * sun.r, c.g * sun.g, c.b * sun.b}; };

        const Rgb own = ofHue(room.hue, 0.62f, 0.60f);            // its owner's colour
        const Rgb hull{0.80f, 0.82f, 0.85f}, hullShade{0.56f, 0.59f, 0.65f}, hullDark{0.34f, 0.37f, 0.44f};
        const Rgb back{0.17f, 0.18f, 0.24f}, backLow{0.12f, 0.13f, 0.18f};
        const Rgb lamp{1.0f, 0.83f, 0.52f};
        const float x0 = -HW + T, x1 = HW - T, y0 = -HH + T, y1 = HH - T;   // the inside
        // Torn at a moment ago: it shudders.
        float shake = room.torn < 0.28f ? (1.0f - room.torn / 0.28f) : 0.0f;
        float sx = shake * 1.6f * std::sin(v.time * 71.0f + (float)room.id);
        float glow = 0.80f + 0.20f * night;                       // the lamp counts for more after dark

        // ---- From outside: its face, shut ------------------------------------
        if (layer == Layer::Front) {
            if (inside >= 0.99f) continue;
            pen.alpha = alpha * (1.0f - inside);
            pen.fill(lit(hull));                                  // plating, a darker course along its foot
            pen.box(x0 + sx, y0, x1 + sx, y1);
            pen.fill(lit(hullShade));
            pen.box(x0 + sx, y0, x1 + sx, y0 + 15.0f);
            pen.fill(lit(own));                                   // the owner's line over that
            pen.box(x0 + sx, y0 + 15.0f, x1 + sx, y0 + 17.0f);
            pen.fill(lit(hullShade));                             // seams between the plates
            for (int k = 1; k <= 2; k++) {
                float x = x0 + (x1 - x0) * (float)k / 3.0f + sx;
                pen.box(x - 0.5f, y0 + 17.0f, x + 0.5f, y1);
            }
            pen.fill(lit(hullDark));                              // the doorways, in shadow, at each end
            pen.box(x0 + sx, y0, x0 + 7.0f + sx, y0 + Room::DOOR);
            pen.box(x1 - 7.0f + sx, y0, x1 + sx, y0 + Room::DOOR);
            // A porthole, the lamp behind it: brighter after dark.
            const float wx = 9.0f + sx, wy = y0 + 39.0f;
            pen.fill(lit(hullDark));
            pen.disc(wx, wy, 10.5f, 24);
            pen.fill(Rgb{0.10f, 0.12f, 0.18f});
            pen.disc(wx, wy, 8.2f, 22);
            pen.fill(lamp, 0.45f + 0.5f * night);
            pen.disc(wx, wy, 8.2f, 22);
            pen.fill(lit(hull), 0.55f);                           // (a glazing bar)
            pen.box(wx - 8.2f, wy - 0.6f, wx + 8.2f, wy + 0.6f);
            continue;
        }

        // ---- Inside: the back wall, in the lamp's light ------------------------
        // (Only as far as it is open; the walls round it are always there.)
        pen.alpha = alpha * inside;
        if (inside > 0.01f) {
        pen.fill(mul(back, glow));
        pen.box(x0 + sx, y0, x1 + sx, y1);
        pen.fill(mul(backLow, glow));                             // a darker dado along the foot of it
        pen.box(x0 + sx, y0, x1 + sx, y0 + 15.0f);
        pen.fill(mul(mixc(back, own, 0.35f), glow));              // ...and a painted line over that
        pen.box(x0 + sx, y0 + 15.0f, x1 + sx, y0 + 17.0f);
        // The pool of light the lamp throws on the wall.
        const float lx = 6.0f + sx, ly = y1 - 15.0f;
        pen.fill(lamp, 0.10f);
        pen.disc(lx, ly - 6.0f, 34.0f, 28);
        pen.fill(lamp, 0.13f);
        pen.disc(lx, ly - 3.0f, 21.0f, 24);

        // A room stands on this one: a ladder up the back wall to the
        // trapdoor in the roof.
        if (room.hatchUp) {
            const float l0 = Room::HATCH_X0 + 7.0f + sx, l1 = Room::HATCH_X1 - 7.0f + sx;
            pen.fill(mul(mixc(hullDark, own, 0.25f), glow));
            pen.line(l0, y0, l0, y1, 1.6f);
            pen.line(l1, y0, l1, y1, 1.6f);
            for (float y = y0 + 7.0f; y < y1 - 2.0f; y += 9.0f) pen.line(l0, y, l1, y, 1.3f);
        }
        // A crate (what you store here), in the owner's colour.
        const float cx0 = x0 + 7.0f + sx, cx1 = cx0 + 24.0f;
        pen.fill(mul(mixc(hullDark, own, 0.30f), glow));
        pen.box(cx0, y0, cx1, y0 + 19.0f);
        pen.fill(mul(mixc(hullShade, own, 0.45f), glow));
        pen.box(cx0, y0 + 13.0f, cx1, y0 + 19.0f);
        pen.fill(mul(own, glow));
        pen.box(cx0 + 9.5f, y0 + 9.0f, cx0 + 14.5f, y0 + 14.0f);
        // The lamp: a cord from the roof, a shade, the light under it.
        pen.fill(mul(hullDark, glow));
        pen.line(lx, y1, lx, ly + 3.0f, 1.2f);
        pen.quad(lx - 3.0f, ly + 3.0f, lx + 3.0f, ly + 3.0f, lx + 6.5f, ly - 2.0f, lx - 6.5f, ly - 2.0f);
        pen.fill(lamp);
        pen.box(lx - 4.0f, ly - 4.6f, lx + 4.0f, ly - 2.0f);
        }
        pen.alpha = alpha;

        // ---- The walls round it ------------------------------------------------
        pen.fill(lit(hullShade));                                 // floor and roof
        pen.box(-HW + sx, -HH, HW + sx, -HH + T);
        pen.box(-HW + sx, HH - T, HW + sx, HH);
        pen.fill(lit(hull));                                      // (their lit upper faces)
        pen.box(-HW + sx, -HH + T - 2.0f, HW + sx, -HH + T);
        pen.box(-HW + sx, HH - 2.2f, HW + sx, HH);
        for (int side = -1; side <= 1; side += 2) {
            float wx0 = side < 0 ? -HW : HW - T, wx1 = wx0 + T;
            pen.fill(lit(hullShade));                             // the wall over each doorway
            pen.box(wx0 + sx, y0 + Room::DOOR, wx1 + sx, HH - T);
            pen.fill(lit(own));                                   // a lintel in the owner's colour
            pen.box(wx0 + sx, y0 + Room::DOOR, wx1 + sx, y0 + Room::DOOR + 3.0f);
        }
        pen.fill(lit(own));                                       // a band of it along the roof
        pen.box(-HW + sx, HH - T, HW + sx, HH - T + 1.8f);
        // The trapdoors: a dark hatch in the roof (a room above) or the floor
        // (a room below), edged in the owner's colour.
        for (int end = 0; end < 2; end++) {
            if (!(end == 0 ? room.hatchUp : room.hatchDown)) continue;
            float ya = end == 0 ? HH - T : -HH, yb = ya + T;
            pen.fill(lit(hullDark));
            pen.box(Room::HATCH_X0 + sx, ya, Room::HATCH_X1 + sx, yb);
            pen.fill(lit(own));
            pen.box(Room::HATCH_X0 + sx, ya, Room::HATCH_X0 + 2.0f + sx, yb);
            pen.box(Room::HATCH_X1 - 2.0f + sx, ya, Room::HATCH_X1 + sx, yb);
        }
        // Rivets along the roof and the floor.
        pen.fill(lit(hullDark));
        for (int k = 0; k < 6; k++) {
            float x = -HW + 9.0f + (Room::W - 18.0f) * (float)k / 5.0f + sx;
            pen.box(x - 0.9f, HH - 4.2f, x + 0.9f, HH - 3.0f);
            pen.box(x - 0.9f, -HH + 1.4f, x + 0.9f, -HH + 2.6f);
        }
        // On the ground: a stub of mast on the roof with the owner's pennant.
        if (!room.buried) {
            const float mx = HW - 15.0f + sx;
            pen.fill(lit(hullDark));
            pen.line(mx, HH, mx, HH + 17.0f, 1.5f);
            float fl = 1.2f * std::sin(v.time * 2.4f + (float)room.id);
            pen.fill(lit(own));
            pen.quad(mx, HH + 17.0f, mx, HH + 10.5f, mx - 11.0f, HH + 13.2f + fl, mx - 11.0f, HH + 14.4f + fl);
        }
        // Torn at: gashes in the walls, more of them the worse it is.
        if (room.hp < 0.995f) {
            static const float gash[7][4] = {{-34, HH - 1, -29, HH - T + 0.5f}, {22, HH - 0.5f, 27, HH - T + 1},
                                             {-HW + 1, 22, -HW + T - 0.5f, 14}, {HW - 1, 30, HW - T + 0.5f, 21},
                                             {-8, HH - 1, -3, HH - T + 0.5f}, {40, HH - 0.5f, 44, HH - T + 1.5f},
                                             {-HW + 0.5f, 3, -HW + T - 1, -3}};
            int n = std::min(7, 1 + (int)((1.0f - room.hp) * 7.0f));
            pen.fill(Rgb{0.07f, 0.07f, 0.10f});
            for (int k = 0; k < n; k++) pen.line(gash[k][0] + sx, gash[k][1], gash[k][2] + sx, gash[k][3], 1.5f);
        }
    }
}

void drawGhost(Renderer2D& r, const Planet& p, const Room& room, bool ok, float time) {
    Vec2 up(cosd(room.rot), sind(room.rot));
    float pulse = 0.75f + 0.25f * std::sin(time * 5.0f);
    Pen pen{r, p, room, up * NearField::WALK_DROP, 1.0f};
    Rgb c = ok ? Rgb{0.56f, 1.0f, 0.88f} : Rgb{1.0f, 0.42f, 0.36f};
    pen.fill(c, 0.13f);
    pen.box(-HW, -HH, HW, HH);
    pen.fill(c, 0.62f * pulse);
    pen.box(-HW, -HH, HW, -HH + T);                               // floor, roof
    pen.box(-HW, HH - T, HW, HH);
    const float y0 = -HH + T;
    pen.box(-HW, y0 + Room::DOOR, -HW + T, HH - T);               // over the doorways
    pen.box(HW - T, y0 + Room::DOOR, HW, HH - T);
}

}  // namespace Rooms
