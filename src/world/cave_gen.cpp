// Natural caves: Planet::buildCaves. One cave system for most mesas, cut as
// bites into the same fine layer the player digs (CarveMap) — so a cave
// collides, draws and cuts away exactly like a dug tunnel — and then furnished
// with formations and things to mine (Planet::caveProps).
//
// A system is laid out in the mesa's own frame: s = distance along the ground
// from the mesa's center, h = height above the (smoothed) ground the mesa
// stands on. Every passage and room is described by its FLOOR, and each bite
// stands on that floor (its center one radius above it), so ceilings can be as
// lumpy as they like while floors stay walkable.
//
// THE CAVE PROPER, in and just under the mesa:
//
//   mouth      a flared opening in a flank, at ground level
//   gallery    the passage in from a mouth, winding a little
//   hall       a tall room under the mesa's top; sometimes a skylight shaft
//              out through the top, sometimes a second gallery out the far
//              flank (a through-cave)
//   descent    a ramp down from the hall's free end — or, in a through-cave, a
//              well in the hall's floor — to
//   cavern     a big room well below ground level, sometimes entered from a
//              ledge partway up its wall
//   grotto     a small room off the cavern, through a low crawl
//   geode      a second, deeper room, lined with crystal (see What glows)
//
// THE NETWORK UNDER IT (most caves; see Net, below): rooms of every size on
// down to a vault as much as 1,900 units under the ground, joined by ramps
// you can walk, level tunnels, and wells you drop down (and need the jetpack,
// or a foothold cut in the wall, to come back up). It branches, some branches
// are dead ends, and some rooms are joined a second way so there are loops.
// It is grown a room at a time from the cavern (and the geode), each new
// piece only kept if it stays clear of everything already cut, inside this
// mesa's own stretch of ground (networks never run into each other) and well
// under the surface. Its heights are measured from a DATUM: the ground
// smoothed right out and never above it, so a room's floor is level even
// where the ground over it is not.
//
// Headroom: the astronaut is about 37 tall; nothing here is lower than 42.
#include "planet.h"
#include <algorithm>
#include <climits>
#include <cmath>

namespace {

const float PI = 3.14159265f;

// Same generator as planet.cpp's (kept local: each cave seeds its own).
struct Rng {
    unsigned int state;
    explicit Rng(unsigned int s) : state(s ? s : 1) {}
    float next01() {
        state = state * 1664525u + 1013904223u;
        return (state >> 8) * (1.0f / 16777216.0f);
    }
    float range(float a, float b) { return a + next01() * (b - a); }
    bool chance(float p) { return next01() < p; }
};

float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

// What part of a cave a spot belongs to: decides what grows there. (The last
// three are the network's: its passages, its rooms, and the vault.)
enum Zone { Gallery, Hall, Descent, Cavern, Grotto, Geode, Tunnel, Deep, Vault };

// A spot on a floor where something might grow. `deep`: its height is from
// the network's datum, not the ground.
struct Site { float s, floor; Zone zone; bool deep; };

struct Builder {
    Rng* rng;
    float angle0;                  // mesa center, degrees
    float degPerUnit;              // degrees of arc per world unit of ground here
    float groundR;                 // the radius those units of ground are measured at
    float s0, ds;                  // ground table: first s, spacing
    const std::vector<float>& G;   // radius of the smoothed ground under the mesa
    const std::vector<float>& D;   // ...and of the network's datum (never above G)
    bool deep = false;             // heights are from the datum (the network) / the ground (the cave proper)

    std::vector<CarveMap::Op> ops;
    std::vector<float> opS;        // each bite's s, for the lookup grid
    std::vector<Site> sites;
    // Every room cut, in order (where a chest might stand). `ways`: how many
    // passages and shafts meet it.
    struct RoomAt { float sc, hf, w, ht; Zone zone; bool deep; size_t site0, site1; int ways; };
    std::vector<RoomAt> rooms;
    // What has been cut, as boxes (along the table, and by radius): how the
    // network tells whether a new piece would run into an old one. `owner`:
    // the room (Net::Node) a piece belongs to, -1 the cave proper.
    struct Box { float s0, s1, r0, r1; int owner; };
    std::vector<Box> boxes;

    Builder(Rng* r, float angle, float dpu, float gR, float first, float step,
            const std::vector<float>& g, const std::vector<float>& d)
        : rng(r), angle0(angle), degPerUnit(dpu), groundR(gR), s0(first), ds(step), G(g), D(d) {}

    float angleAt(float s) const { return angle0 + s * degPerUnit; }
    float table(const std::vector<float>& T, float s) const {
        float f = clampf((s - s0) / ds, 0.0f, (float)T.size() - 1.001f);
        int i = (int)f;
        return T[i] + (T[i + 1] - T[i]) * (f - i);
    }
    float ground(float s) const { return table(G, s); }
    float datum(float s) const { return table(D, s); }
    float base(float s) const { return deep ? datum(s) : ground(s); }
    Vec2 at(float s, float h) const {
        float a = angleAt(s), r = base(s) + h;
        return Vec2(cosd(a) * r, sind(a) * r);
    }
    // How much shorter a stretch of the table is, in true world units, at a
    // height: the ground is a circle, and deep down the same arc is less far.
    float kap(float s, float h) const { return (base(s) + h) / groundR; }
    void bite(float s, float h, float r) {
        ops.push_back({at(s, h), r});
        opS.push_back(s);
    }

    // A passage whose floor runs from (sa, ha) to (sb, hb), easing in height at
    // both ends so it meets what it joins level. `rough` adds pockets in the
    // ceiling.
    void passage(float sa, float ha, float sb, float hb, float ra, float rb, float rough, Zone zone) {
        float run = (sb - sa) * (deep ? kap(0.5f * (sa + sb), 0.5f * (ha + hb)) : 1.0f);
        float len = sqrtf(run * run + (hb - ha) * (hb - ha));
        int n = std::max(1, (int)(len / 4.0f));
        float ph = rng->range(0.0f, 6.28f), wave = rng->range(0.045f, 0.075f);
        float nextSite = rng->range(8.0f, 20.0f);
        for (int i = 0; i <= n; i++) {
            float u = (float)i / n, e = u * u * (3.0f - 2.0f * u);
            float s = sa + (sb - sa) * u, h = ha + (hb - ha) * e;
            float r = ra + (rb - ra) * u + 3.0f * sinf(len * u * wave + ph);
            if (r < 21.0f) r = 21.0f;
            bite(s, h + r, r);
            if (rough > 0.0f && rng->chance(0.07f * rough)) {
                float rn = rng->range(10.0f, 17.0f), lift = rng->range(4.0f, rn * 0.9f);
                bite(s + rng->range(-6.0f, 6.0f), h + 2.0f * r + lift - rn, rn);
            }
            if (len * u >= nextSite) {
                sites.push_back({s, h, zone, deep});
                nextSite += rng->range(15.0f, 27.0f);
            }
        }
    }

    // A room `w` wide and up to `ht` tall standing on a level floor at hf:
    // a run of small bites for the floor itself, then domes of different
    // sizes over it — tallest in the middle — and pockets in the roof.
    void room(float sc, float hf, float w, float ht, float rough, Zone zone) {
        size_t site0 = sites.size();
        int n = std::max(1, (int)(w / 4.0f));
        for (int i = 0; i <= n; i++) bite(sc - w * 0.5f + w * i / n, hf + 23.0f, 23.0f);
        auto profile = [&](float x) { return 0.45f + 0.55f * (0.5f + 0.5f * cosf(PI * x / (w * 1.05f))); };
        float x = -w * 0.5f + 20.0f;
        while (x <= w * 0.5f - 20.0f) {
            float R = clampf(ht * 0.5f * profile(x) * rng->range(0.82f, 1.0f), 24.0f, w * 0.5f);
            bite(sc + x, hf + R, R);
            x += R * rng->range(0.35f, 0.55f);
        }
        int pockets = (int)(w / 42.0f * rough);
        for (int i = 0; i < pockets; i++) {
            float px = rng->range(-0.42f, 0.42f) * w;
            float rn = rng->range(12.0f, 22.0f), lift = rng->range(4.0f, rn);
            bite(sc + px, hf + ht * profile(px) * 0.8f + lift - rn, rn);
        }
        for (float sx = -w * 0.5f + rng->range(6.0f, 14.0f); sx < w * 0.5f; sx += rng->range(11.0f, 18.0f))
            sites.push_back({sc + sx, hf, zone, deep});
        rooms.push_back({sc, hf, w, ht, zone, deep, site0, sites.size(), 2});
    }

    // A wandering vertical shaft from ha up to hb, widening by `flare` over
    // its last 60 units (a funnel where it breaks the surface).
    void shaft(float s, float ha, float hb, float r, float flare, float sway = 7.0f) {
        float ph = rng->range(0.0f, 6.28f);
        int n = std::max(1, (int)ceilf((hb - ha) / 5.0f));
        for (int i = 0; i <= n; i++) {
            float h = ha + (hb - ha) * (float)i / (float)n;      // (the last bite right at hb)
            float t = clampf((h - (hb - 60.0f)) / 60.0f, 0.0f, 1.0f);
            // (Straight where it ends, so it meets what it was aimed at.)
            float ease = clampf(std::min(h - ha, hb - h) / 60.0f, 0.0f, 1.0f);
            float off = sway <= 7.0f ? 7.0f * sinf(h * 0.035f + ph) : sway * ease * sinf(h * 0.022f + ph);
            bite(s + off, h, r + flare * t * t);
        }
    }

    // Box up the bites [from, to), `per` of them to a box (a passage's bites
    // run along it, so a few boxes follow its line; a room is one).
    void boxUp(size_t from, size_t to, int owner, int per) {
        for (size_t k = from; k < to;) {
            Box bx{1.0e9f, -1.0e9f, 1.0e9f, -1.0e9f, owner};
            size_t end = per == INT_MAX ? to : std::min(to, k + (size_t)per);
            for (size_t j = k; j < end; j++) {
                float R = ops[j].local.length(), rad = ops[j].radius;
                float along = rad * groundR / std::max(R, 1.0f);
                bx.s0 = std::min(bx.s0, opS[j] - along); bx.s1 = std::max(bx.s1, opS[j] + along);
                bx.r0 = std::min(bx.r0, R - rad);        bx.r1 = std::max(bx.r1, R + rad);
            }
            boxes.push_back(bx);
            k = end;
        }
    }
};

// ---- The network under a cave -------------------------------------------------
// Grown from the cave's own cavern (and geode): pick a room that still has a
// way out — an end, or its floor — and try a piece from there:
//
//   ramp     a slope you can walk, down (or sometimes up) from an end to a
//            new room
//   chute    a steep one: you slide down it, and need the jetpack to get
//            back up
//   tunnel   a more or less level passage from an end to a new room, with
//            a dip or a rise every couple of hundred units
//   well     a shaft in the floor to a new room underneath: mostly a drop
//            the jetpack can take you back up, now and then a long one it
//            cannot (you cut yourself a foothold on the way: the user,
//            "They'll have to carve into the wall to make another launch
//            spot")
//   spur     a low crawl to a small dead end
//
// The piece is cut, boxed, and kept only if its boxes are clear of every
// other piece (bar the room it leaves from), inside the territory and well
// under the ground; otherwise it is taken back out. Mostly the newest room
// is carried on from, so the network runs on; otherwise any room, so it
// branches. It goes down by stages (Net::limit): the first rooms keep near
// the top and only the later ones may reach the bottom, so each level
// spreads sideways before the next. Then a vault below the lowest room, and
// last a pass that joins rooms that happen to lie side by side or one over
// the other a second way: the loops.
struct Net {
    enum { L = 0, R = 1, FLOOR = 2, ROOF = 3 };
    struct Node {
        float sc, w, ht;       // center and width along the table, and height
        float hf;              // its floor: from the datum, or (upper) from the ground
        bool upper;            // one of the cave's own rooms
        bool taken[4];         // a piece joins it there (L, R, FLOOR, ROOF)
        bool used[4];          // ...or that way has been given up on: nothing more is tried there
        int fails[3];          // how often a piece from there would not fit
        bool dead;             // nothing more leaves it (a spur, the vault)
        int ways;              // passages and shafts that meet it
        int room;              // Builder::rooms
    };
    struct Dim { float w, ht; bool hall; };

    Builder& b;
    Rng& rng;
    float sLo, sHi;            // the territory, along the table
    float maxDepth;            // floors no lower than this under the datum
    float limit;               // ...and the next room no lower than this: the network goes down by stages
    std::vector<Node> nodes;
    std::vector<std::pair<int, int>> joined;
    int halls = 0;
    int vaultNode = -1;

    Net(Builder& builder, Rng& r, float lo, float hi, float depth)
        : b(builder), rng(r), sLo(lo), sHi(hi), maxDepth(depth), limit(depth) {}

    // A room's floor at s, from the datum.
    float floorAt(const Node& n, float s) const { return n.upper ? n.hf + b.ground(s) - b.datum(s) : n.hf; }
    // Where a passage joins a room's floor, `in` short of its end.
    float endS(const Node& n, float dir, float in = 40.0f) const { return n.sc + dir * (n.w * 0.5f - in); }

    struct Mark { size_t ops, sites, rooms, boxes; };
    Mark mark() const { return {b.ops.size(), b.sites.size(), b.rooms.size(), b.boxes.size()}; }
    void undo(const Mark& m) {
        b.ops.resize(m.ops); b.opS.resize(m.ops); b.sites.resize(m.sites);
        b.rooms.resize(m.rooms); b.boxes.resize(m.boxes);
    }
    // Does what was cut since the mark stay inside the territory, under the
    // ground, and clear of every piece but the rooms it joins?
    bool fits(const Mark& m, int joinA, int joinB = -2) const {
        const float ROCK = 26.0f;      // rock left between two pieces
        for (size_t i = m.boxes; i < b.boxes.size(); i++) {
            const Builder::Box& x = b.boxes[i];
            if (x.s0 < sLo || x.s1 > sHi) return false;
            for (float s : {x.s0, 0.5f * (x.s0 + x.s1), x.s1})
                if (x.r1 > b.ground(s) - 70.0f) return false;
            for (size_t j = 0; j < m.boxes; j++) {
                const Builder::Box& y = b.boxes[j];
                if (y.owner == joinA || y.owner == joinB) continue;
                if (x.s0 - ROCK < y.s1 && y.s0 - ROCK < x.s1 && x.r0 - ROCK < y.r1 && y.r0 - ROCK < x.r1) return false;
            }
        }
        return true;
    }

    // A new room's size: mostly chambers, some caverns, a few small ones, a
    // long low gallery or a tall narrow one now and then, and (twice a
    // network at most) a great hall.
    Dim dims(float depth) {
        float u = rng.next01();
        if (u < 0.10f && halls < 2 && depth > 450.0f) return {rng.range(640.0f, 900.0f), rng.range(230.0f, 310.0f), true};
        if (u < 0.30f) return {rng.range(400.0f, 600.0f), rng.range(150.0f, 230.0f), false};
        if (u < 0.70f) return {rng.range(240.0f, 400.0f), rng.range(90.0f, 150.0f), false};
        if (u < 0.80f) return {rng.range(480.0f, 720.0f), rng.range(72.0f, 96.0f), false};
        if (u < 0.88f) return {rng.range(190.0f, 250.0f), rng.range(170.0f, 230.0f), false};
        return {rng.range(160.0f, 230.0f), rng.range(70.0f, 95.0f), false};
    }
    int add(int from, float sc, float w, const Dim& d, float hf, int enteredBy, int leftBy, bool dead) {
        Node n{};
        n.sc = sc; n.w = w; n.ht = d.ht; n.hf = hf;
        n.used[enteredBy] = n.taken[enteredBy] = true;
        n.dead = dead;
        n.ways = 1;
        n.room = (int)b.rooms.size() - 1;
        nodes.push_back(n);
        nodes[from].used[leftBy] = nodes[from].taken[leftBy] = true;
        nodes[from].ways++;
        joined.push_back({from, (int)nodes.size() - 1});
        if (d.hall) halls++;
        return (int)nodes.size() - 1;
    }

    // `force`: the room to end in (the vault's), allowed `extra` below the
    // depth the rest keeps to. `steep`: a chute, not a ramp: you slide down
    // it, and it takes the jetpack to get back up. `up`: it climbs.
    bool ramp(int pi, float dir, bool steep, bool up = false, const Dim* force = nullptr, Zone zone = Deep, float extra = 0.0f) {
        const Node p = nodes[pi];
        float sA = endS(p, dir), hA = floorAt(p, sA);
        float drop = steep ? rng.range(210.0f, 430.0f) : rng.range(70.0f, 270.0f);
        if (up) drop = -rng.range(70.0f, 210.0f);
        if (hA - drop < -(limit + extra)) drop = 70.0f;
        if (hA - drop < -(limit + extra)) return false;
        float k = b.kap(sA, hA - drop);
        float sB = sA + dir * fabsf(drop) * (steep ? rng.range(0.95f, 1.35f) : rng.range(1.9f, 2.6f)) / k;
        Dim d = force ? *force : dims(-(hA - drop));
        float w = d.w / k, sC = sB + dir * (w * 0.5f - 90.0f / k);
        Mark m = mark();
        int id = (int)nodes.size();
        b.passage(sA, hA, sB, hA - drop, 25.0f, steep ? 24.0f : 26.0f, 1.0f, Descent);
        b.boxUp(m.ops, b.ops.size(), id, 20);
        size_t o = b.ops.size();
        b.room(sC, hA - drop, w, d.ht, 1.3f, zone);
        b.boxUp(o, b.ops.size(), id, INT_MAX);
        if (!fits(m, pi)) { undo(m); return false; }
        add(pi, sC, w, d, hA - drop, dir > 0.0f ? L : R, dir > 0.0f ? R : L, force != nullptr);
        return true;
    }
    bool tunnel(int pi, float dir, const Dim* force = nullptr, Zone zone = Deep, float extra = 0.0f) {
        const Node p = nodes[pi];
        float sA = endS(p, dir), hA = floorAt(p, sA);
        float len = rng.range(200.0f, 640.0f), dh = rng.range(-60.0f, 60.0f);
        if (hA + dh < -(limit + extra)) dh = 0.0f;
        float k = b.kap(sA, hA);
        float sB = sA + dir * len / k;
        Dim d = force ? *force : dims(-(hA + dh));
        float w = d.w / k, sC = sB + dir * (w * 0.5f - 60.0f / k);
        float r = rng.range(22.0f, 31.0f);
        Mark m = mark();
        int id = (int)nodes.size();
        // It winds: a dip or a rise every couple of hundred units.
        int legs = std::max(1, (int)(len / 190.0f));
        float s0 = sA, h0 = hA, r0 = r;
        for (int i = 1; i <= legs; i++) {
            float u = (float)i / legs;
            float s1 = i == legs ? sB : sA + dir * len * (u + rng.range(-0.08f, 0.08f)) / k;
            float h1 = i == legs ? hA + dh : hA + dh * u + rng.range(-36.0f, 36.0f);
            float r1 = i == legs ? r : r + rng.range(-3.0f, 5.0f);
            b.passage(s0, h0, s1, h1, r0, r1, 1.0f, Tunnel);
            s0 = s1; h0 = h1; r0 = r1;
        }
        b.boxUp(m.ops, b.ops.size(), id, 20);
        size_t o = b.ops.size();
        b.room(sC, hA + dh, w, d.ht, 1.3f, zone);
        b.boxUp(o, b.ops.size(), id, INT_MAX);
        if (!fits(m, pi)) { undo(m); return false; }
        add(pi, sC, w, d, hA + dh, dir > 0.0f ? L : R, dir > 0.0f ? R : L, force != nullptr);
        return true;
    }
    bool well(int pi, const Dim* force = nullptr, Zone zone = Deep, float extra = 0.0f) {
        const Node p = nodes[pi];
        float sW = p.sc + rng.range(-0.25f, 0.25f) * p.w, hTop = floorAt(p, sW);
        float drop = (!force && rng.chance(0.15f)) ? rng.range(450.0f, 800.0f) : rng.range(190.0f, 380.0f);
        Dim d = force ? *force : dims(-(hTop - drop));
        if (drop < d.ht + 70.0f) drop = d.ht + rng.range(70.0f, 140.0f);     // rock between the two rooms
        if (hTop - drop < -(limit + extra)) drop = d.ht + 80.0f;             // (the shortest there is)
        float hf = hTop - drop;
        if (hf < -(limit + extra)) return false;
        float k = b.kap(sW, hf);
        float w = d.w / k, sC = sW + rng.range(-0.2f, 0.2f) * w;
        Mark m = mark();
        int id = (int)nodes.size();
        b.room(sC, hf, w, d.ht, 1.3f, zone);
        b.boxUp(m.ops, b.ops.size(), id, INT_MAX);
        size_t o = b.ops.size();
        b.shaft(sW, hf + d.ht * 0.45f, hTop + 14.0f, 22.0f, 0.0f, drop > 430.0f ? 14.0f : 7.0f);
        b.boxUp(o, b.ops.size(), id, 16);
        if (!fits(m, pi)) { undo(m); return false; }
        add(pi, sC, w, d, hf, ROOF, FLOOR, force != nullptr);
        return true;
    }
    bool spur(int pi, float dir) {
        const Node p = nodes[pi];
        float g0 = endS(p, dir, 30.0f), hA = floorAt(p, g0);
        float k = b.kap(g0, hA);
        float g1 = g0 + dir * rng.range(70.0f, 130.0f) / k;
        float drop = rng.range(5.0f, 30.0f);
        Dim d{rng.range(120.0f, 170.0f), rng.range(70.0f, 100.0f), false};
        float w = d.w / k, sC = g1 + dir * (w * 0.5f - 25.0f / k);
        Mark m = mark();
        int id = (int)nodes.size();
        b.passage(g0, hA, g1, hA - drop, 22.0f, 21.0f, 0.5f, Descent);
        b.boxUp(m.ops, b.ops.size(), id, 20);
        size_t o = b.ops.size();
        b.room(sC, hA - drop, w, d.ht, 1.2f, Grotto);
        b.boxUp(o, b.ops.size(), id, INT_MAX);
        if (!fits(m, pi)) { undo(m); return false; }
        add(pi, sC, w, d, hA - drop, dir > 0.0f ? L : R, dir > 0.0f ? R : L, true);
        return true;
    }

    // Can anything more leave this room? Its floor only counts while there
    // is depth left for a well from it.
    bool canDrop(const Node& n, float by) const { return floorAt(n, n.sc) - by >= -limit; }
    bool open(const Node& n) const {
        return !n.dead && (!n.used[L] || !n.used[R] || (!n.used[FLOOR] && canDrop(n, 190.0f)));
    }
    void grow(int target) {
        int roots = (int)nodes.size(), misses = 0;
        float top = 0.0f;                    // the lowest floor it starts from
        for (const Node& n : nodes) top = std::max(top, -floorAt(n, n.sc));
        while ((int)nodes.size() - roots < target && misses < target * 40) {
            // By stages: the first rooms keep near the top, and only the
            // later ones may go all the way down. So the network spreads
            // sideways as it goes down, and is not one long drop.
            int made = (int)nodes.size() - roots;
            limit = top + std::max(280.0f, (maxDepth - top) * std::min(1.0f, 0.22f + 1.3f * (float)(made + 1) / (float)target));
            limit = std::min(limit, std::max(maxDepth, top + 280.0f));
            int pi = -1;
            if (rng.chance(0.55f)) {
                for (int i = (int)nodes.size() - 1; i >= 0 && pi < 0; i--)
                    if (open(nodes[i])) pi = i;
            } else {
                int n = 0;
                for (const Node& q : nodes) n += open(q);
                int pick = (int)(rng.next01() * n);
                for (int i = 0; i < (int)nodes.size() && pi < 0; i++)
                    if (open(nodes[i]) && pick-- == 0) pi = i;
            }
            if (pi < 0) { misses++; continue; }
            // Which way out: an end, mostly; the floor less often.
            float wt[3] = {nodes[pi].used[L] ? 0.0f : 1.0f, nodes[pi].used[R] ? 0.0f : 1.0f,
                           (nodes[pi].used[FLOOR] || !canDrop(nodes[pi], 190.0f)) ? 0.0f : 0.5f};
            float pick = rng.next01() * (wt[0] + wt[1] + wt[2]);
            int way = pick < wt[0] ? L : (pick < wt[0] + wt[1] ? R : FLOOR);
            if (wt[way] <= 0.0f) way = wt[L] > 0.0f ? L : (wt[R] > 0.0f ? R : FLOOR);
            bool ok;
            if (way == FLOOR) {
                ok = well(pi);
            } else {
                // From an end: a ramp down (four times in ten), a chute, a
                // ramp up, a tunnel, or a spur.
                float dir = way == L ? -1.0f : 1.0f, u = rng.next01();
                if (canDrop(nodes[pi], 70.0f) && u < 0.40f)       ok = ramp(pi, dir, false);
                else if (canDrop(nodes[pi], 210.0f) && u < 0.54f) ok = ramp(pi, dir, true);
                else if (!nodes[pi].upper && u < 0.62f)           ok = ramp(pi, dir, false, true);
                else if (u < 0.89f)                               ok = tunnel(pi, dir);
                else                                              ok = spur(pi, dir);
            }
            if (!ok) {
                misses++;
                // (No room that way: stop trying it.)
                if (++nodes[pi].fails[way] >= 4) nodes[pi].used[way] = true;
            }
        }
        limit = maxDepth;
    }

    // The vault: one more room under the lowest, a dead end. If nothing
    // fits there, the lowest room is it.
    void vault() {
        int low = -1;
        for (int i = 0; i < (int)nodes.size(); i++) {
            const Node& n = nodes[i];
            if (n.upper || n.dead) continue;
            if (low < 0 || n.hf < nodes[low].hf) low = i;
        }
        if (low < 0) return;
        Dim d{rng.range(260.0f, 340.0f), rng.range(100.0f, 130.0f), false};
        const float EXTRA = 340.0f;      // (it may go lower than the rest)
        bool made = false;
        for (int t = 0; t < 4 && !made && !nodes[low].taken[FLOOR]; t++) made = well(low, &d, Vault, EXTRA);
        for (int t = 0; t < 8 && !made; t++) {
            float dir = (t & 1) ? 1.0f : -1.0f;
            if (nodes[low].taken[dir > 0.0f ? R : L]) continue;
            made = t < 6 ? ramp(low, dir, t >= 4, false, &d, Vault, EXTRA) : tunnel(low, dir, &d, Vault, EXTRA);
        }
        if (made) { vaultNode = (int)nodes.size() - 1; return; }
        vaultNode = low;
        nodes[low].dead = true;
        Builder::RoomAt& rm = b.rooms[nodes[low].room];
        rm.zone = Vault;
        for (size_t i = rm.site0; i < rm.site1; i++) b.sites[i].zone = Vault;
    }

    // Join rooms a second way, where two lie right for it: the loops.
    void link(int most) {
        struct Cand { int a, c; bool down; float len; };
        std::vector<Cand> cands;
        auto adjacent = [&](int a, int c) {
            for (const auto& e : joined)
                if ((e.first == a && e.second == c) || (e.first == c && e.second == a)) return true;
            return false;
        };
        // Where a well from A's floor could come down through C's roof.
        auto over = [&](const Node& A, const Node& C, float& lo, float& hi) {
            lo = std::max(A.sc - 0.28f * A.w, C.sc - 0.28f * C.w);
            hi = std::min(A.sc + 0.28f * A.w, C.sc + 0.28f * C.w);
            return hi > lo;
        };
        for (int a = 0; a < (int)nodes.size(); a++) {
            for (int c = 0; c < (int)nodes.size(); c++) {
                const Node& A = nodes[a];
                const Node& C = nodes[c];
                if (a == c || A.dead || C.dead || adjacent(a, c)) continue;
                // Side by side: A's right end to C's left.
                if (!A.taken[R] && !C.taken[L] && C.sc > A.sc) {
                    float sA = endS(A, 1.0f), sC = endS(C, -1.0f);
                    if (sC > sA) {
                        float hA = floorAt(A, sA), hC = floorAt(C, sC);
                        float run = (sC - sA) * b.kap(0.5f * (sA + sC), 0.5f * (hA + hC)), dh = fabsf(hC - hA);
                        if (run >= 130.0f && run <= 760.0f && dh <= 0.5f * run) cands.push_back({a, c, false, run + dh});
                    }
                }
                // One over the other: a well in A's floor to C's roof.
                float lo, hi;
                if (!A.taken[FLOOR] && !C.taken[ROOF] && over(A, C, lo, hi)) {
                    float sW = 0.5f * (lo + hi);
                    float gap = floorAt(A, sW) - (floorAt(C, sW) + C.ht);
                    if (gap >= 60.0f && gap <= 700.0f) cands.push_back({a, c, true, gap});
                }
            }
        }
        std::stable_sort(cands.begin(), cands.end(), [](const Cand& x, const Cand& y) { return x.len < y.len; });
        int made = 0;
        for (const Cand& cd : cands) {
            if (made >= most) break;
            const Node A = nodes[cd.a], C = nodes[cd.c];
            if (adjacent(cd.a, cd.c)) continue;
            if (cd.down ? (A.taken[FLOOR] || C.taken[ROOF]) : (A.taken[R] || C.taken[L])) continue;
            if (!rng.chance(0.8f)) continue;
            Mark m = mark();
            int id = 1000000 + made;
            if (cd.down) {
                float lo, hi;
                over(A, C, lo, hi);
                float sW = rng.range(lo, hi);
                b.shaft(sW, floorAt(C, sW) + C.ht * 0.45f, floorAt(A, sW) + 14.0f, 22.0f, 0.0f, cd.len > 380.0f ? 14.0f : 7.0f);
                b.boxUp(m.ops, b.ops.size(), id, 16);
            } else {
                float sA = endS(A, 1.0f), sC = endS(C, -1.0f);
                float hA = floorAt(A, sA), hC = floorAt(C, sC);
                float r = rng.range(22.0f, 29.0f);
                b.passage(sA, hA, sC, hC, r, r, 1.0f, fabsf(hC - hA) > 60.0f ? Descent : Tunnel);
                b.boxUp(m.ops, b.ops.size(), id, 20);
            }
            if (!fits(m, cd.a, cd.c)) { undo(m); continue; }
            int wa = cd.down ? FLOOR : R, wc = cd.down ? ROOF : L;
            nodes[cd.a].used[wa] = nodes[cd.a].taken[wa] = true;
            nodes[cd.c].used[wc] = nodes[cd.c].taken[wc] = true;
            nodes[cd.a].ways++;
            nodes[cd.c].ways++;
            joined.push_back({cd.a, cd.c});
            made++;
        }
    }
};

// Distance to the cave's open space at a point (negative inside it): the same
// min-over-bites the carve layer starts from, with the bites binned along the
// ground and by how far down they are, so a query only looks at the ones
// nearby. Good enough to find floors, ceilings and walls for furnishing.
struct CaveSdf {
    const std::vector<CarveMap::Op>& ops;
    float sMin, rMin, cell;
    int ns, nr;
    std::vector<std::vector<int>> bins;

    CaveSdf(const std::vector<CarveMap::Op>& o, const std::vector<float>& opS, float lo, float hi, float groundR)
        : ops(o), sMin(lo), rMin(0.0f), cell(64.0f), ns(0), nr(0) {
        float rMax = 0.0f;
        rMin = 1.0e9f;
        for (const CarveMap::Op& op : ops) {
            float R = op.local.length();
            rMin = std::min(rMin, R - op.radius);
            rMax = std::max(rMax, R + op.radius);
        }
        if (ops.empty()) rMin = 0.0f;
        rMin -= 40.0f;
        ns = (int)((hi - lo) / cell) + 2;
        nr = (int)((rMax + 40.0f - rMin) / cell) + 2;
        bins.resize((size_t)ns * nr);
        for (size_t k = 0; k < ops.size(); k++) {
            float R = ops[k].local.length();
            float reach = ops[k].radius * 1.2f + 10.0f;
            // (Along the table a bite reaches further, the further down it is.)
            float along = reach * groundR / std::max(R, 1.0f);
            int b0 = std::max(0, (int)((opS[k] - along - sMin) / cell));
            int b1 = std::min(ns - 1, (int)((opS[k] + along - sMin) / cell));
            int c0 = std::max(0, (int)((R - reach - rMin) / cell));
            int c1 = std::min(nr - 1, (int)((R + reach - rMin) / cell));
            for (int c = c0; c <= c1; c++)
                for (int b = b0; b <= b1; b++) bins[(size_t)c * ns + b].push_back((int)k);
        }
    }
    float operator()(float s, Vec2 p) const {
        int b = (int)((s - sMin) / cell);
        int c = (int)((p.length() - rMin) / cell);
        if (b < 0 || b >= ns || c < 0 || c >= nr) return 1.0e4f;
        float best = 1.0e4f;
        for (int k : bins[(size_t)c * ns + b]) {
            float dx = p.x - ops[k].local.x, dy = p.y - ops[k].local.y;
            float v = sqrtf(dx * dx + dy * dy) - ops[k].radius;
            if (v < best) best = v;
        }
        return best;
    }
};

}  // namespace

void Planet::buildCaves() {
    cavesBuilt_ = true;
    caveProps.clear();
    caveMouths.clear();
    chests.clear();
    caveRooms.clear();
    if (mesas.empty()) return;

    std::vector<CarveMap::Op> natural;
    using Kind = CaveProp::Kind;

    for (size_t mi = 0; mi < mesas.size(); mi++) {
        const Mesa& m = mesas[mi];
        Rng rng(seed ^ (0x63617665u + (unsigned)mi * 7919u));
        if (rng.chance(0.15f)) continue;                      // a few mesas are solid

        // The mesa in true world units: its angles are laid out at baseRadius,
        // the ground it stands on is usually a good deal further out.
        float groundR = surfaceRadius(m.angle) - m.height;
        float k = groundR / baseRadius;
        float W = m.half * k, E = m.edge * k, H = m.height;
        float degPerUnit = 180.0f / (PI * groundR);

        // This cave's own stretch of ground: out from each foot as far as
        // SPREAD, or to short of halfway to the next mesa that way. Nothing
        // of it is cut outside that, so two caves never run into each other.
        const float SPREAD = 1500.0f;
        float terr[2] = {SPREAD, SPREAD};                     // [0]: toward smaller angles
        for (size_t oi = 0; oi < mesas.size(); oi++) {
            if (oi == mi) continue;
            float da = std::fmod(mesas[oi].angle - m.angle + 540.0f, 360.0f) - 180.0f;
            float gap = fabsf(da) / degPerUnit - W - mesas[oi].half * k;
            int side = da < 0.0f ? 0 : 1;
            terr[side] = std::min(terr[side], gap * 0.5f - 60.0f);
        }
        float limL = W + std::max(terr[0], 120.0f), limR = W + std::max(terr[1], 120.0f);
        // (The cave proper keeps to within 600 of the feet, as it always has.)
        float upL = std::min(limL, W + 600.0f), upR = std::min(limR, W + 600.0f);

        // The ground the mesa stands on: the field's own outline minus what
        // the mesa adds, averaged over a few hundred units (the grid blurs the
        // flanks, so the difference is lumpy right at them).
        const float L = std::max(std::max(limL, limR), W + 600.0f) + 180.0f, DS = 8.0f;
        std::vector<float> G((size_t)(2.0f * L / DS) + 2);
        for (size_t i = 0; i < G.size(); i++) {
            float a = m.angle + (-L + i * DS) * degPerUnit, sum = 0.0f;
            for (int j = -4; j <= 4; j++) {
                float aj = a + j * 40.0f * degPerUnit;
                sum += surfaceRadius(aj) - mesaOffset(aj);
            }
            G[i] = sum / 9.0f;
        }
        // The network's datum: that ground with its slopes taken down to one
        // in eight (each point as low as the lowest ground near it allows),
        // then smoothed. Never above the ground.
        std::vector<float> D = G;
        {
            const float SLOPE = 0.125f * DS;
            for (size_t i = 1; i < D.size(); i++) D[i] = std::min(D[i], D[i - 1] + SLOPE);
            for (size_t i = D.size() - 1; i-- > 0;) D[i] = std::min(D[i], D[i + 1] + SLOPE);
            std::vector<float> T = D;
            const int R = 8;
            for (int i = 0; i < (int)D.size(); i++) {
                float sum = 0.0f;
                int n = 0;
                for (int j = std::max(0, i - R); j <= std::min((int)D.size() - 1, i + R); j++, n++) sum += T[j];
                D[i] = std::min(G[i], sum / n);
            }
        }
        Builder b(&rng, m.angle, degPerUnit, groundR, -L, DS, G, D);
        auto topAt = [&](float s) { return surfaceRadius(b.angleAt(s)) - b.ground(s); };

        // ---- Layout -----------------------------------------------------------
        // Where a flank has risen far enough to cut into: just in from the
        // foot, so the mouth opens in the slope and not as a trench before it.
        auto riseAt = [&](float x) {
            float t = clampf((W - x) / E, 0.0f, 1.0f);
            return H * t * t * (3.0f - 2.0f * t);
        };
        float xIn = W;
        while (xIn > 0.0f && riseAt(xIn) < 6.0f) xIn -= 2.0f;
        xIn += 10.0f;

        float e = rng.chance(0.5f) ? -1.0f : 1.0f;            // the flank the main mouth is in
        bool through = rng.chance(0.45f);
        float flat = W - E;                                   // half-width of the full-height top
        float climb = rng.next01() * std::min(30.0f, std::max(0.0f, H - 130.0f));
        float hallH = std::min(H - 44.0f - climb, rng.range(90.0f, 150.0f));
        float hallW = std::min(rng.range(220.0f, 360.0f), 2.0f * flat - 100.0f);
        float sH = rng.range(-1.0f, 1.0f) * std::max(0.0f, flat - hallW * 0.5f - 20.0f) * 0.7f;

        // Mouth (flared), gallery, hall.
        float sE = e * xIn, sM = sE - e * 110.0f;
        float nearEdge = sH + e * (hallW * 0.5f - 40.0f), farEdge = sH - e * (hallW * 0.5f - 40.0f);
        b.passage(sE, -1.0f, sM, 0.0f, 36.0f, 26.0f, 1.0f, Gallery);
        b.passage(sM, 0.0f, nearEdge, climb, 26.0f, 27.0f, 1.0f, Gallery);
        b.room(sH, climb, hallW, hallH, 1.0f, Hall);
        if (through) {
            float sE2 = -e * xIn, sM2 = sE2 + e * 110.0f;
            b.passage(farEdge, climb, sM2, 0.0f, 27.0f, 26.0f, 1.0f, Gallery);
            b.passage(sM2, 0.0f, sE2, -1.0f, 26.0f, 36.0f, 1.0f, Gallery);
        }
        // Skylight: a shaft from the hall's roof out through the top, ending
        // well above the ground so its mouth is open air.
        if (rng.chance(through ? 0.4f : 0.7f)) {
            float sS = sH + rng.range(-0.25f, 0.25f) * hallW;
            b.shaft(sS, climb + hallH * 0.55f, topAt(sS) + 24.0f, 21.0f, 13.0f);
        }
        // A side pocket up off the gallery, where the mesa is tall enough to
        // hold one above it: a steep little ramp to a crystal nook.
        {
            float room = fabsf(flat * e - nearEdge);          // gallery under the full-height top
            if (H - climb >= 178.0f && room >= 230.0f && rng.chance(0.6f)) {
                float sp = nearEdge + e * rng.range(110.0f, room - 110.0f);
                b.passage(sp, climb * 0.5f, sp + e * 85.0f, 64.0f, 22.0f, 22.0f, 0.0f, Gallery);
                b.room(sp + e * 110.0f, 64.0f, 110.0f, std::min(62.0f, H - 64.0f - 46.0f), 0.8f, Grotto);
                b.rooms.back().ways = 1;
            }
        }

        // ---- The deep -----------------------------------------------------------
        // The cavern and the geode are where the network under the cave
        // starts from: what is taken of each (an end a passage uses, the
        // roof a well comes through) is noted as they are cut.
        std::vector<Net::Node> roots;
        struct Span { size_t op0, op1; };
        std::vector<Span> rootOps;                            // each root's own bites
        auto rootOf = [&](size_t op0) {
            const Builder::RoomAt& rm = b.rooms.back();
            Net::Node n{};
            n.sc = rm.sc; n.w = rm.w; n.ht = rm.ht; n.hf = rm.hf;
            n.upper = true;
            n.ways = 1;
            n.room = (int)b.rooms.size() - 1;
            roots.push_back(n);
            rootOps.push_back({op0, b.ops.size()});
            return (int)roots.size() - 1;
        };
        auto takeEnd = [&](int root, float dir) {
            if (root < 0) return;
            int way = dir > 0.0f ? Net::R : Net::L;
            roots[root].used[way] = roots[root].taken[way] = true;
            roots[root].ways++;
        };
        if (rng.chance(0.85f)) {
            // As far out as this side's ground goes, with room.
            auto within = [&](float s) { return s >= -upL && s <= upR; };
            float D1 = rng.range(140.0f, 260.0f);             // cavern roof-to-ground and then some
            float ledge = rng.chance(0.5f) ? rng.range(25.0f, 50.0f) : 0.0f;
            float cavW = rng.range(320.0f, 560.0f);
            float cavH = std::min(rng.range(120.0f, 200.0f), D1 + ledge - 52.0f);
            float hc = -D1 - ledge;                           // cavern floor
            float sC;                                         // cavern center
            float d;                                          // the way the system heads as it goes down
            int cavern = -1;
            if (through) {
                // Both ends of the hall are taken: a well in its floor drops
                // into a cavern directly underneath.
                d = rng.chance(0.5f) ? -1.0f : 1.0f;
                float sW = sH + rng.range(-0.2f, 0.2f) * hallW;
                sC = sW + rng.range(-0.15f, 0.15f) * cavW;
                size_t o = b.ops.size();
                b.room(sC, hc, cavW, cavH, 1.4f, Cavern);
                cavern = rootOf(o);
                roots[cavern].used[Net::ROOF] = roots[cavern].taken[Net::ROOF] = true;
                b.shaft(sW, hc + cavH * 0.45f, climb + 14.0f, 21.0f, 0.0f);
            } else {
                // A ramp down out of the hall's free end, arriving in the
                // cavern's side — sometimes on a ledge above its floor.
                d = -e;
                float sA = farEdge - d * 10.0f;
                float run = D1 * rng.range(1.9f, 2.4f);
                float sB = sA + d * run;
                cavW = std::min(cavW, (d > 0.0f ? upR : upL) - fabsf(sB) + 90.0f);
                sC = sB + d * (cavW * 0.5f - 90.0f);
                if (cavW >= 240.0f) {
                    b.passage(sA, climb, sB, -D1, 25.0f, 26.0f, 1.0f, Descent);
                    size_t o = b.ops.size();
                    b.room(sC, hc, cavW, cavH, 1.4f, Cavern);
                    cavern = rootOf(o);
                    takeEnd(cavern, -d);
                    roots[cavern].ways--;                     // (counted once already)
                } else {
                    cavW = 0.0f;
                }
            }
            if (cavW > 0.0f) {
                // Off the cavern's ends: a grotto through a low crawl, and/or a
                // second ramp down to the geode room.
                auto roomFor = [&](float dir, float need) { return within(sC + dir * (cavW * 0.5f + need)); };
                auto grotto = [&](float dir) {
                    float g0 = sC + dir * (cavW * 0.5f - 30.0f);
                    float g1 = g0 + dir * rng.range(70.0f, 130.0f);
                    float drop = rng.range(5.0f, 30.0f);
                    float gw = rng.range(120.0f, 170.0f), gh = rng.range(70.0f, 100.0f);
                    b.passage(g0, hc, g1, hc - drop, 22.0f, 21.0f, 0.5f, Descent);
                    b.room(g1 + dir * (gw * 0.5f - 25.0f), hc - drop, gw, gh, 1.2f, Grotto);
                    b.rooms.back().ways = 1;
                    takeEnd(cavern, dir);
                };
                bool deeper = rng.chance(0.45f);
                float gd = d;                                 // the end the second level leaves from
                if (deeper && !roomFor(gd, 620.0f)) gd = -gd;
                if (deeper && roomFor(gd, 620.0f) && !(gd == -d && !through)) {
                    float D2 = rng.range(110.0f, 170.0f);
                    float g0 = sC + gd * (cavW * 0.5f - 30.0f);
                    float g1 = g0 + gd * D2 * rng.range(1.9f, 2.3f);
                    float gw = rng.range(220.0f, 300.0f), gh = std::min(rng.range(90.0f, 125.0f), D2 - 42.0f);
                    b.passage(g0, hc, g1, hc - D2, 25.0f, 25.0f, 1.0f, Descent);
                    size_t o = b.ops.size();
                    b.room(g1 + gd * (gw * 0.5f - 60.0f), hc - D2, gw, gh, 1.3f, Geode);
                    b.rooms.back().ways = 1;
                    takeEnd(cavern, gd);
                    int geode = rootOf(o);
                    takeEnd(geode, -gd);
                    roots[geode].ways--;
                    if (roomFor(-gd, 330.0f) && !(-gd == -d && !through) && rng.chance(0.6f)) grotto(-gd);
                } else {
                    if (roomFor(d, 330.0f)) grotto(d);
                    if (through && roomFor(-d, 330.0f) && rng.chance(0.5f)) grotto(-d);
                }
            }
        }

        // ---- The network --------------------------------------------------------
        // Under most caves that have a cavern. How big: a few rooms and a
        // few hundred units, up to twenty rooms and 1,900 — and no deeper
        // than a fifth of the way to the world's middle (a small moon's
        // run shallower). Its own stream of numbers.
        int vaultRoom = -1;
        size_t deepRoom0 = b.rooms.size();
        {
            Rng drng(seed ^ (0x64656570u + (unsigned)mi * 7919u));
            if (!roots.empty() && drng.chance(0.85f)) {
                float size = drng.next01();
                int target;
                float depth;
                if (size < 0.30f)      { target = 6 + (int)(drng.next01() * 4.0f);   depth = drng.range(600.0f, 850.0f); }
                else if (size < 0.70f) { target = 12 + (int)(drng.next01() * 7.0f);  depth = drng.range(950.0f, 1300.0f); }
                else                   { target = 22 + (int)(drng.next01() * 11.0f); depth = drng.range(1450.0f, 1900.0f); }
                depth = std::min(depth, 0.2f * groundR);

                // What the cave proper has cut, boxed: the roots' own rooms
                // as theirs, the rest as nobody's.
                size_t at = 0;
                for (size_t r = 0; r < roots.size(); r++) {
                    b.boxUp(at, rootOps[r].op0, -1, 20);
                    b.boxUp(rootOps[r].op0, rootOps[r].op1, (int)r, INT_MAX);
                    at = rootOps[r].op1;
                }
                b.boxUp(at, b.ops.size(), -1, 20);

                Net net(b, drng, -limL + 40.0f, limR - 40.0f, depth);
                net.nodes = roots;
                b.rng = &drng;
                b.deep = true;
                net.grow(target);
                if (net.nodes.size() > roots.size()) {
                    net.vault();
                    net.link(1 + (int)((net.nodes.size() - roots.size()) * 0.4f));
                    if (net.vaultNode >= 0) vaultRoom = net.nodes[net.vaultNode].room;
                }
                b.deep = false;
                b.rng = &rng;
                for (const Net::Node& n : net.nodes) b.rooms[n.room].ways = n.ways;
            }
        }

        // ---- Furnish --------------------------------------------------------------
        CaveSdf sdf(b.ops, b.opS, -L, L, groundR);
        auto addProp = [&](Vec2 local, float dir, float size, Kind kind, bool inside, float frontChance) {
            CaveProp q{};
            q.local = local;
            q.dir = dir;
            q.size = size;
            q.phase = rng.range(0.0f, 6.2831853f);
            q.kind = kind;
            q.front = rng.chance(frontChance);
            q.inside = inside;
            q.hp = 1.0f;
            q.goneFor = 0.0f;
            caveProps.push_back(q);
        };
        // Search along a line of constant s for where the open space ends.
        // (Heights here are in whichever frame the builder is set to.)
        auto edgeH = [&](float s, float hOpen, float step, float reach) {
            float lo = hOpen;
            for (float t = step; fabsf(t) <= reach; t += step) {
                float hi = hOpen + t;
                if (sdf(s, b.at(s, hi)) >= 0.0f) {
                    for (int it = 0; it < 8; it++) {
                        float mid = 0.5f * (lo + hi);
                        if (sdf(s, b.at(s, mid)) >= 0.0f) hi = mid; else lo = mid;
                    }
                    return 0.5f * (lo + hi);
                }
                lo = hi;
            }
            return 1.0e9f;      // nothing within reach
        };
        // What is there at a site: the floor and ceiling over it (in the
        // frame b.deep says), whether that ceiling is rock, and how far under
        // the surface it lies. ok = false where it is not open after all, or
        // too near the open air to be inside.
        struct Spot { bool ok; float a, hFloor, hCeil, gap, under; bool roof; Vec2 floorPt, ceilPt; };
        auto spotAt = [&](float s, float hGuess) {
            Spot sp{};
            sp.a = b.angleAt(s);
            if (sdf(s, b.at(s, hGuess + 14.0f)) > -5.0f) return sp;        // not open here after all
            // Inside enough to be hidden from the surface (the mouth's own
            // rim is furnished separately, below).
            sp.under = surfaceRadius(sp.a) - (b.base(s) + hGuess);
            if (sp.under < 36.0f) return sp;
            sp.hCeil = edgeH(s, hGuess + 14.0f, 3.0f, 340.0f);
            sp.hFloor = edgeH(s, hGuess + 14.0f, -3.0f, 60.0f);
            if (sp.hCeil > 1.0e8f || sp.hFloor > 1.0e8f) return sp;
            sp.gap = sp.hCeil - sp.hFloor;
            // A "ceiling" that is open air (a skylight, a mouth) grows nothing.
            Vec2 above = b.at(s, sp.hCeil + 4.0f);
            sp.roof = terrainAt(Vec2(center.x + above.x, center.y + above.y)) > 0.0f;
            sp.floorPt = b.at(s, sp.hFloor);
            sp.ceilPt = b.at(s, sp.hCeil);
            sp.ok = true;
            return sp;
        };
        // Set a crystal or a gold vein in the rock round a site: on the floor
        // (`floorShare` of the time), on the ceiling, or out of a wall.
        auto setIn = [&](Rng& r, float s, const Spot& sp, Kind kind, float size, float floorShare) {
            float where = r.next01();
            if (where < floorShare) {
                addProp(sp.floorPt, sp.a + r.range(-14.0f, 14.0f), size, kind, true, 0.2f);
            } else if (where < 0.75f && sp.roof) {
                addProp(sp.ceilPt, sp.a + 180.0f + r.range(-14.0f, 14.0f), size, kind, true, 0.15f);
            } else {
                // On a wall: out sideways from partway up, to where the rock starts.
                float side = r.chance(0.5f) ? -1.0f : 1.0f;
                float h = sp.hFloor + r.range(12.0f, std::max(14.0f, std::min(sp.gap, 160.0f) * 0.6f));
                float lo = 0.0f, hit = -1.0f;
                for (float t = 4.0f; t <= 260.0f; t += 4.0f) {
                    if (sdf(s + side * t, b.at(s + side * t, h)) >= 0.0f) { hit = t; break; }
                    lo = t;
                }
                if (hit < 0.0f) return;
                for (int it = 0; it < 6; it++) {
                    float mid = 0.5f * (lo + hit);
                    if (sdf(s + side * mid, b.at(s + side * mid, h)) >= 0.0f) hit = mid; else lo = mid;
                }
                float sw = s + side * hit;
                // It grows back out of the wall, tipped a little upward.
                addProp(b.at(sw, h), b.angleAt(sw) - side * r.range(55.0f, 95.0f), size, kind, true, 0.15f);
            }
        };

        // What grows where: chances per site, by zone. (What glows is not
        // here: it is a find, placed room by room below.)
        struct Mix { float tite, mite, column, gold; };
        static const Mix mixes[] = {
            /* Gallery */ {0.30f, 0.20f, 0.04f, 0.00f},
            /* Hall    */ {0.40f, 0.24f, 0.06f, 0.00f},
            /* Descent */ {0.30f, 0.18f, 0.03f, 0.03f},
            /* Cavern  */ {0.42f, 0.26f, 0.07f, 0.04f},
            /* Grotto  */ {0.20f, 0.10f, 0.00f, 0.06f},
            /* Geode   */ {0.26f, 0.14f, 0.03f, 0.14f},
            /* Tunnel  */ {0.30f, 0.18f, 0.03f, 0.04f},
            /* Deep    */ {0.42f, 0.26f, 0.07f, 0.05f},
            /* Vault   */ {0.24f, 0.12f, 0.03f, 0.18f},
        };
        for (const Site& site : b.sites) {
            b.deep = site.deep;
            float s = site.s;
            const Mix& mx = mixes[site.zone];
            Spot sp = spotAt(s, site.floor);
            if (!sp.ok) continue;
            // The network's gold: more of it the further down.
            float rich = site.deep ? 1.0f + 0.7f * clampf((sp.under - 300.0f) / 1200.0f, 0.0f, 1.0f) : 1.0f;

            if (sp.roof && sp.gap >= 46.0f && sp.gap <= 105.0f && rng.chance(mx.column)) {
                addProp(sp.floorPt, sp.a, sp.gap, Kind::Column, true, 0.3f);
                continue;
            }
            if (sp.roof && rng.chance(mx.tite))
                addProp(sp.ceilPt, sp.a + 180.0f, std::min(sp.gap * 0.42f, rng.range(14.0f, 30.0f + std::min(sp.gap, 200.0f) * 0.18f)),
                        Kind::Stalactite, true, 0.2f);
            if (rng.chance(mx.mite))
                addProp(sp.floorPt, sp.a, std::min(sp.gap * 0.33f, rng.range(10.0f, 24.0f + std::min(sp.gap, 200.0f) * 0.10f)),
                        Kind::Stalagmite, true, 0.2f);
            if (rng.chance(mx.gold * rich)) setIn(rng, s, sp, Kind::GoldVein, rng.range(11.0f, 17.0f), 0.0f);
        }

        // ---- What glows: finds, deep down ----------------------------------------
        // Crystals and glowcaps are not scattered through the caves: nothing
        // glows above GLOW_TOP, and below it they come all together, as a
        // CRYSTAL ROOM (walls, floor and ceiling grown over with the world's
        // crystal) or a PATCH of glowcaps on a stretch of a room's floor. Most
        // rooms have neither. (The user, 2026-12-04: "Maybe you only see it at
        // depths, come upon a patch of mushrooms or a room that's crystals.")
        // Their own stream of numbers, like the chests'.
        {
            const float GLOW_TOP = 400.0f;      // units under the ground: nothing glows above
            Rng grng(seed ^ (0x676c6f77u + (unsigned)mi * 7919u));
            for (const Builder::RoomAt& rm : b.rooms) {
                b.deep = rm.deep;
                float under = surfaceRadius(b.angleAt(rm.sc)) - (b.base(rm.sc) + rm.hf);
                float pCrystal = 0.0f, pPatch = 0.0f, crystalSize = 26.0f;
                switch (rm.zone) {
                    case Geode:  pCrystal = 1.0f;  crystalSize = 30.0f; break;   // a cave's crystal room
                    case Vault:  pCrystal = 1.0f;  crystalSize = 34.0f; break;   // the bottom of a network
                    case Grotto: pCrystal = 0.25f; pPatch = 0.15f; crystalSize = 26.0f; break;   // off the cavern; a spur's end
                    case Cavern: pPatch = 0.25f; break;
                    case Deep:   pCrystal = 0.015f; pPatch = 0.06f; crystalSize = 28.0f; break;   // the network's rooms
                    default: break;                                                      // halls: too near the top
                }
                // (A cave's geode is its crystal room however deep it is:
                // mostly 300 to 700 down, and its chest is a crystal room's.)
                float top = rm.zone == Geode ? 0.0f : GLOW_TOP;
                float roll = grng.next01();
                if (under < top) continue;
                if (roll < pCrystal) {
                    // A crystal room: most of its floor sites, and the walls
                    // and ceiling round them.
                    for (size_t i = rm.site0; i < rm.site1; i++) {
                        const Site& site = b.sites[i];
                        if (!grng.chance(0.6f)) continue;
                        Spot sp = spotAt(site.s, site.floor);
                        if (!sp.ok || sp.under < top) continue;
                        setIn(grng, site.s, sp, Kind::Crystal, crystalSize * grng.range(0.7f, 1.2f), 0.45f);
                    }
                } else if (roll < pCrystal + pPatch) {
                    // A patch of glowcaps: a stretch of floor 60 to 130 units
                    // across, crowded, the biggest caps toward its middle.
                    float k = b.kap(rm.sc, rm.hf);
                    float half = grng.range(30.0f, 65.0f) / k;
                    float mid = rm.sc + grng.range(-0.3f, 0.3f) * std::max(0.0f, rm.w - 2.0f * half);
                    for (float s = mid - half; s <= mid + half; s += grng.range(5.0f, 9.0f) / k) {
                        float e = 1.0f - fabsf(s - mid) / half;                   // 1 in the middle, 0 at the edges
                        if (!grng.chance(0.55f + 0.4f * e)) continue;
                        Spot sp = spotAt(s, rm.hf);
                        if (!sp.ok || sp.under < GLOW_TOP) continue;
                        addProp(sp.floorPt, sp.a + grng.range(-8.0f, 8.0f), grng.range(6.0f, 9.0f) + 7.0f * e * grng.next01(),
                                Kind::Glowcap, true, 0.3f);
                    }
                }
            }
        }
        b.deep = false;

        // ---- The chests -------------------------------------------------------------
        // One in the cave proper: in the lowest room it has that is not the
        // hall just inside its mouth (the geode if there is one, else a
        // grotto off the cavern or the cavern itself, else the nook up off
        // the gallery; a cave that is only a hall has none). Then the
        // network's: one in the vault, and one in about half of its other
        // dead ends. Each on a level stretch of floor with headroom, toward
        // the middle of its room. (Their own stream of numbers: nothing
        // above draws differently for them.)
        {
            Rng crng(seed ^ (0x63686573u + (unsigned)mi * 7919u));
            int ordinal = 0;
            auto place = [&](const Builder::RoomAt& rm, bool crystal, bool vault) {
                b.deep = rm.deep;
                float first = crng.range(-0.22f, 0.22f);
                const float tries[11] = {first, -first, 0.0f, 0.3f, -0.3f, 0.12f, -0.12f, 0.2f, -0.2f, 0.38f, -0.38f};
                // The first of those spots with nothing growing over it; if
                // every one has, the one with the least.
                Chest pick{};
                int pickCrowd = -1;
                for (float u : tries) {
                    float s = rm.sc + u * rm.w, a = b.angleAt(s);
                    if (sdf(s, b.at(s, rm.hf + 14.0f)) > -5.0f) continue;
                    float hFloor = edgeH(s, rm.hf + 14.0f, -3.0f, 60.0f);
                    float hCeil = edgeH(s, rm.hf + 14.0f, 3.0f, 340.0f);
                    if (hFloor > 1.0e8f || hCeil > 1.0e8f || hCeil - hFloor < 48.0f) continue;
                    // Level under it: the floor a chest's width either side.
                    bool level = true;
                    for (float side : {-15.0f, 15.0f}) {
                        if (sdf(s + side, b.at(s + side, rm.hf + 14.0f)) > -5.0f) { level = false; break; }
                        float hf2 = edgeH(s + side, rm.hf + 14.0f, -3.0f, 60.0f);
                        if (hf2 > 1.0e8f || fabsf(hf2 - hFloor) > 7.0f) level = false;
                    }
                    if (!level) continue;
                    Chest c{};
                    c.local = b.at(s, hFloor);
                    c.dir = a;
                    c.depth = surfaceRadius(a) - c.local.length();
                    if (c.depth < 30.0f) continue;           // (too near the open air to be a find)
                    c.seed = (seed ^ (0x9e3779b9u * (unsigned)(mi + 1))) * 2654435761u + 0x63686573u +
                             (unsigned)ordinal * 0x85ebca6bu;
                    c.deepest = crystal;
                    c.vault = vault;
                    // What stands on the floor by it: a formation drawn in
                    // front of the walker would hide it, one behind would
                    // stand through it.
                    int crowd = 0;
                    for (const CaveProp& q : caveProps) {
                        if (q.kind == CaveProp::Stalactite || q.kind == CaveProp::GoldVein) continue;
                        float d = (q.local - c.local).length();
                        if (d < 34.0f) crowd += q.front ? 3 : 1;
                        else if (d < 52.0f && q.front) crowd += 1;
                    }
                    if (pickCrowd < 0 || crowd < pickCrowd) { pick = c; pickCrowd = crowd; }
                    if (crowd == 0) break;
                }
                ordinal++;
                b.deep = false;
                if (pickCrowd < 0) return;
                chests.push_back(pick);
                // Whatever does stand by it stands behind it: nothing is
                // drawn over a chest but whoever has come for it.
                for (CaveProp& q : caveProps)
                    if (q.front && (q.local - pick.local).length() < 46.0f) q.front = false;
            };
            int best = -1;
            for (int ri = 0; ri < (int)deepRoom0; ri++) {
                if (b.rooms[ri].zone == Hall) continue;
                if (best < 0 || b.rooms[ri].hf < b.rooms[best].hf) best = ri;
            }
            if (best >= 0) place(b.rooms[best], b.rooms[best].zone == Geode, false);
            if (vaultRoom >= 0) place(b.rooms[vaultRoom], true, true);
            for (int ri = (int)deepRoom0; ri < (int)b.rooms.size(); ri++) {
                if (ri == vaultRoom || b.rooms[ri].ways != 1) continue;
                if (crng.chance(0.5f)) place(b.rooms[ri], false, false);
            }
        }

        // ---- The rooms, for whoever asks ---------------------------------------------
        for (int ri = 0; ri < (int)b.rooms.size(); ri++) {
            const Builder::RoomAt& rm = b.rooms[ri];
            b.deep = rm.deep;
            CaveRoom cr{};
            cr.local = b.at(rm.sc, rm.hf);
            cr.dir = b.angleAt(rm.sc);
            cr.width = rm.w * b.kap(rm.sc, rm.hf);
            cr.height = rm.ht;
            cr.depth = surfaceRadius(cr.dir) - cr.local.length();
            cr.kind = rm.zone == Hall ? CaveRoom::Hall : rm.zone == Cavern ? CaveRoom::Cavern
                    : rm.zone == Grotto ? CaveRoom::Grotto : rm.zone == Geode ? CaveRoom::Geode
                    : rm.zone == Vault ? CaveRoom::Vault : CaveRoom::Chamber;
            cr.deep = rm.deep;
            cr.end = rm.ways <= 1;
            cr.cave = (short)mi;
            caveRooms.push_back(cr);
        }
        b.deep = false;

        // ---- Mouths ---------------------------------------------------------------
        // Wherever the cave has cut the ground's outline away. Each gets its
        // rim of rubble, loses whatever the surface had growing over it, and
        // is handed to the shader for its uneven edge.
        float runStart = 0.0f;
        bool open = false;
        for (float s = -L + 20.0f; s <= L - 20.0f; s += 4.0f) {
            float a = b.angleAt(s), r = surfaceRadius(a) - 2.0f;
            bool cut = sdf(s, Vec2(cosd(a) * r, sind(a) * r)) < 0.0f;
            if (cut && !open) { open = true; runStart = s; }
            if (!cut && open) {
                open = false;
                float sa = runStart - 4.0f, sb = s;
                caveMouths.push_back({b.angleAt(0.5f * (sa + sb)), 0.5f * (sb - sa) * degPerUnit + 14.0f * degPerUnit});
                for (int side = -1; side <= 1; side += 2) {
                    int n = 1 + (int)(rng.next01() * 2.6f);
                    float off = rng.range(5.0f, 14.0f);
                    for (int j = 0; j < n; j++) {
                        float sr = (side < 0 ? sa : sb) + side * off;
                        float ar = b.angleAt(sr), rr = surfaceRadius(ar);
                        addProp(Vec2(cosd(ar) * rr, sind(ar) * rr), ar, rng.range(10.0f, 24.0f), Kind::Boulder, false, 0.4f);
                        off += rng.range(14.0f, 30.0f);
                    }
                }
                // Plants and stones can't stand over an opening. (Marked gone
                // for good rather than erased, so indices into the list —
                // the laser's target, say — stay what they were.)
                float lo = b.angleAt(sa - 8.0f), hi = b.angleAt(sb + 8.0f);
                for (Harvestable& h : harvest) {
                    float da = std::fmod(h.angle - m.angle + 540.0f, 360.0f) - 180.0f;
                    if (m.angle + da < lo || m.angle + da > hi) continue;
                    h.grow = 0.0f;
                    h.regrowIn = 1.0e30f;
                }
            }
        }

        natural.insert(natural.end(), b.ops.begin(), b.ops.end());
    }
    if (natural.empty()) return;

    digOps_.insert(digOps_.begin(), natural.begin(), natural.end());
    naturalOps_ = (int)natural.size();
    carve.release();          // rebuilt (caves included) on the next focusCarve
}
