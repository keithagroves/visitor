#include "lander.h"
#include <algorithm>
#include <cmath>

void Lander::reset() {
    vel = Vec2(0, 0);
    pos = Vec2(0, 0);
    rotation = targetRotation = -90.0f;
    fuel = gDebug.maxFuel;
    thrusting = 0.0f;
    thrustLevel = 0.0f;
    active = true;
    crashed = false;
    landed = false;
    altitude = 0.0f;
    anim = 0.0f;
    ignition = 0.0f;
    spool = 1.0f;
}

void Lander::spawnOnPlanet(const Planet& planet, float angle) {
    // Drop in just above the surface; orient the ship's "top" radially outward
    // so W thrusts away from the planet (rotation = angle + 90, per lander.js).
    float surf = planet.surfaceRadius(angle);
    float r = surf + 2000.0f;  // drop in high enough to fly the descent
    pos = Vec2(planet.center.x + r * cosd(angle),
               planet.center.y + r * sind(angle));
    // Start co-moving with the planet: it is travelling along its orbit, and a
    // ship spawned at rest in the world frame would watch it race away.
    vel = planet.orbitVel;
    rotation = targetRotation = angle + 90.0f;
    active = true;
    crashed = false;
    landed = false;
}

void Lander::rotate(float direction) {
    targetRotation += direction * 15.0f;
}

void Lander::setThrust(float power) {
    if (fuel <= 0) power = 0;
    thrusting = power;
}

Vec2 Lander::gravityAt(const Planet& planet, Vec2 p) const {
    float dx = planet.center.x - p.x;
    float dy = planet.center.y - p.y;
    float distSq = dx * dx + dy * dy;
    if (distSq < 1.0f) distSq = 1.0f;
    float distance = sqrtf(distSq);
    float force = planet.gravity / distSq;
    return Vec2((dx / distance) * force, (dy / distance) * force);
}

namespace {
// The worlds are carried: each goes round its parent on a fixed circle, and
// nothing else moves it. A planet does not feel the other planets or its own
// moon; a moon goes round the star exactly as its planet does, so the star
// pulls it, in effect, as it pulls the PLANET. A ship flying free beside a
// world feels all of those pulls where the ship is. Against the world that
// difference is a push from nowhere, the same all round it:
//   - beside a moon, the star's pull there less its pull at the planet (the
//     home moon is a seventh as far from its planet as the planet is from
//     the star): 0.0013 units a frame, every frame, turning with the month.
//     That is as strong as the planet's own disturbance of an orbit round
//     the moon. Nothing stayed in orbit round a moon through it: a ship left
//     on the one path the planet does not disturb was 15% of its speed off
//     it in half a minute;
//   - beside any world, the pull of the other planets: 0.0003 or so near the
//     home world, which stretches an orbit round it steadily (about 0.03 of
//     eccentricity a minute: into the air inside five).
//
// So beside a world the ship is carried as the world is: it is pushed as
// the world's own circles push the world, less what the other bodies would
// pull the world with (carryOf). What is left of the others is how their
// pull differs between the ship and the world: the true tide. (Found making
// the autopilot keep an orbit round the home moon, 2026-12-07. The warp
// already flew a ship beside a world much like this: main.cpp, warpFrame.)
//
// "Beside": within CARRY_NEAR times the distance at which the world's parent
// takes a ship away from it (reachOf), fading out to CARRY_FAR times that. A
// moon inside its planet's reach comes first. A ship is only ever beside ONE
// world's worth: where two reaches overlap they share it (carryShares).
const float CARRY_NEAR = 1.0f, CARRY_FAR = 2.0f;
const int   CARRY_MAX = 16;   // bodies looked at (a system has ten or so)
// The pull of a body of this weight at `c`, on something at `p`.
Vec2 pullOf(float gm, Vec2 c, Vec2 p) {
    float dx = c.x - p.x, dy = c.y - p.y;
    float distSq = dx * dx + dy * dy;
    if (distSq < 1.0f) distSq = 1.0f;
    float d = sqrtf(distSq), f = gm / distSq;
    return Vec2(dx / d * f, dy / d * f);
}
// How far out from a world its parent takes a ship away from it (0: the
// star, which nothing carries).
float reachOf(const std::vector<Planet>& planets, int n, int b) {
    const Planet& w = planets[b];
    if (w.orbitParent < 0 || w.orbitParent >= n) return 0.0f;
    return w.orbitRadius * cbrtf(w.gravity / (3.0f * std::max(1.0f, planets[w.orbitParent].gravity)));
}
// How much a ship `d` from a world's center is carried with it (0..1).
float carried(float d, float reach) {
    if (reach <= 0.0f) return 0.0f;
    float t = (d - reach * CARRY_NEAR) / (reach * (CARRY_FAR - CARRY_NEAR));
    t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
    return 1.0f - t * t * (3.0f - 2.0f * t);
}
// What carries world `b`, less what the others would pull it with: the push
// a ship right beside it gets on top of everybody's pull on the ship.
// `center(i)`: where body i is. (A world pinned on its orbit, by the debug
// panel's time of day, is not being swung round by its parent.)
template <class CenterOf>
Vec2 carryOf(const std::vector<Planet>& planets, int n, const CenterOf& center, int b) {
    Vec2 a(0, 0);
    for (int k = b, guard = 0; guard < 4; guard++) {
        int parent = planets[k].orbitParent;
        if (parent < 0 || parent >= n) break;
        if (!planets[k].orbitPinned) a += pullOf(planets[parent].gravity, center(parent), center(k));
        k = parent;
    }
    for (int o = 0; o < n; o++)
        if (o != b) a -= pullOf(planets[o].gravity, center(o), center(b));
    return a;
}
bool isMoon(const std::vector<Planet>& planets, int n, int b) {
    int parent = planets[b].orbitParent;
    return parent >= 0 && parent < n && planets[parent].orbitParent >= 0 && planets[parent].orbitParent < n;
}
// How much of the ship each world carries: `w[b]`, from how far it is from
// each (`d`), how far each one's carrying reaches (`reach`, 0 = not at all)
// and which are moons. Never more than 1 between them all.
//
// Planets can stand closer together than their reaches (seed 7: the home
// world and the next one out pass 283,000 apart, with reaches of 182,000 and
// 177,000, and the fade runs to twice that). A ship in low orbit round one
// is then inside the fading edge of the other as well. Carried by both, it
// was pushed with the second one's whole "less what the others pull it
// with": the home world's own pull out there, 0.0013 a frame, half of it
// landing on a ship that was nowhere near that world. An orbit round the
// home world was 8% out of shape two minutes after the autopilot let go of
// it. So the worlds in reach split the ship between them by how deep in each
// one's reach it is, steeply (the sixth power): beside one world, the
// other's share is a thousandth; halfway between two, half each.
void carryShares(int n, const float* d, const float* reach, const bool* moon, float* w) {
    float left = 1.0f;
    float depth[CARRY_MAX];
    for (int b = 0; b < n; b++) w[b] = 0.0f;
    for (int pass = 0; pass < 2 && left > 0.0f; pass++) {
        float sum = 0.0f;
        for (int b = 0; b < n; b++) {
            depth[b] = 0.0f;
            if (moon[b] != (pass == 0)) continue;
            float c = carried(d[b], reach[b]);
            if (c <= 0.0f) continue;
            float x = std::min(100.0f, reach[b] / std::max(1.0f, d[b]));
            x *= x;
            depth[b] = x * x * x;
            w[b] = c;
            sum += depth[b];
        }
        if (sum <= 0.0f) continue;
        float took = 0.0f;
        for (int b = 0; b < n; b++) {
            if (depth[b] <= 0.0f) continue;
            float share = w[b] * depth[b] / sum;
            took += share;
            w[b] = share * left;
        }
        left *= 1.0f - took;
    }
}
}

Vec2 Lander::gravityAt(const std::vector<Planet>& planets, Vec2 p) const {
    Vec2 g(0, 0);
    for (const Planet& pl : planets) g += gravityAt(pl, p);
    // Beside a world: carried as it is (see above).
    const int n = std::min((int)planets.size(), CARRY_MAX);
    float d[CARRY_MAX], reach[CARRY_MAX], w[CARRY_MAX];
    bool moon[CARRY_MAX];
    bool any = false;
    for (int b = 0; b < n; b++) {
        d[b] = (p - planets[b].center).length();
        reach[b] = reachOf(planets, n, b);
        moon[b] = isMoon(planets, n, b);
        if (reach[b] > 0.0f && d[b] < reach[b] * CARRY_FAR) any = true;
    }
    if (!any) return g;
    carryShares(n, d, reach, moon, w);
    auto center = [&](int i) { return planets[i].center; };
    for (int b = 0; b < n; b++)
        if (w[b] > 0.0f) g += carryOf(planets, n, center, b) * w[b];
    return g;
}

namespace {
// The air at a point: the strongest atmosphere over all bodies (they never
// overlap in practice, so this is "the one you're inside"; density 0 in open
// space) and the velocity that air moves with — its planet's orbital motion.
// Drag pulls the ship toward THAT velocity, not toward rest in the world
// frame: the atmosphere travels with its planet.
struct Air { float density; Vec2 vel; };
Air systemAir(const std::vector<Planet>& planets, Vec2 p) {
    Air air{0.0f, Vec2(0, 0)};
    for (const Planet& pl : planets) {
        float d = pl.atmosphericDensity(p.x, p.y) * pl.look.dragScale;
        if (d > air.density) { air.density = d; air.vel = pl.orbitVel; }
    }
    return air;
}
}

void Lander::update(const std::vector<Planet>& planets, float timeScale) {
    if (!active) return;

    anim += timeScale;

    if (thrusting > 0 && fuel <= 0) thrusting = 0;

    // Smooth rotation toward the target heading.
    rotation += (targetRotation - rotation) * 0.3f * timeScale;

    // Substep count from current atmospheric density: the multiplicative drag
    // form collapses to zero when k*dt approaches 1, so split the step to keep
    // each slice in the stable regime.
    float densityNow = systemAir(planets, pos).density;
    float kdt = gDebug.atmosphereDrag * densityNow * timeScale;
    int substeps = (int)std::ceil(kdt / SUBSTEP_MAX_KDT);
    if (substeps < 1) substeps = 1;
    float dt = timeScale / substeps;

    // Fuel burn is per-frame, independent of substep slicing.
    if (thrusting > 0 && fuel > 0) {
        fuel -= gDebug.fuelBurn * thrusting * timeScale;
    }

    // Just off the pad the push is only a little more than the ship's weight,
    // so it rises slowly at first; it builds to full over gDebug.liftSpool
    // seconds (eased in, so most of the gain comes late). Over in a few
    // seconds whether the engine is held or not.
    float push = gDebug.thrust;
    if (spool < 1.0f) {
        float floor = std::min(push, liftWeight + std::max(0.012f, liftWeight * 0.15f));
        push = floor + (push - floor) * (spool * spool);
        spool = gDebug.liftSpool > 0.0f ? std::min(1.0f, spool + timeScale / (gDebug.liftSpool * 60.0f)) : 1.0f;
    }

    for (int i = 0; i < substeps; i++) {
        // Gravity: sum over every body in the system.
        vel += gravityAt(planets, pos) * dt;

        // Thrust along the ship's local "up": (sin(rot), -cos(rot)).
        if (thrusting > 0 && fuel > 0) {
            float force = push * thrusting * dt;
            vel.x += sind(rotation) * force;
            vel.y -= cosd(rotation) * force;
        }

        // Atmospheric drag toward the air's own velocity (the planet's frame).
        Air air = systemAir(planets, pos);
        if (air.density > 0) {
            float factor = 1.0f - gDebug.atmosphereDrag * air.density * dt;
            if (factor < 0) factor = 0;
            vel = air.vel + (vel - air.vel) * factor;
        }

        // Velocity clamp.
        float speedSq = vel.lengthSq();
        if (speedSq > TOP_SPEED * TOP_SPEED) {
            float speed = sqrtf(speedSq);
            vel *= TOP_SPEED / speed;
        }

        pos += vel * dt;
    }

    if (fuel < 0) fuel = 0;
    thrustLevel += (thrusting - thrustLevel) * 0.4f;
}

bool Lander::isUpright(const Planet& planet) const {
    float tx = planet.center.x - pos.x;
    float ty = planet.center.y - pos.y;
    float d = sqrtf(tx * tx + ty * ty);
    if (d < 1e-6f) return false;
    tx /= d; ty /= d;
    // Local +Y is the ship's "legs" direction after rotation.
    float bottomX = -sind(rotation);
    float bottomY = cosd(rotation);
    float alignment = bottomX * tx + bottomY * ty;
    return alignment >= cosd(LANDING_MAX_TILT);
}

namespace {
// Where a landed ship's center rests, as a radius from the body's center at a
// given angle: the base sunk below the terrain silhouette line, so the ground
// reads as extending toward the viewer (the ~40 degree view angle of the
// ground-ellipse language). The hull base sits 22*SCALE below center; it
// rests on the blob shadow's contact point, which sits radius*1.5*0.64 (the
// shadow drop in drawBlobShadow) below the line.
//
// On water it floats: the same place against the water's surface, a little
// lower in it — the water in front of the walking line then laps a third of
// the way up the hull.
float restRadius(const Planet& planet, float angleDeg, float shipRadius) {
    float rest = planet.surfaceRadius(angleDeg) + 22.0f * Lander::SCALE - shipRadius * 1.5f * 0.64f;
    if (planet.overWater(angleDeg)) {
        float afloat = planet.seaRadius() + 22.0f * Lander::SCALE - shipRadius * 1.5f * 0.64f - Lander::FLOAT_DRAFT;
        if (afloat > rest) rest = afloat;
    }
    return rest;
}

// Shortest signed turn from one heading to another, degrees.
float turnTo(float from, float to) {
    float d = fmodf(to - from + 540.0f, 360.0f);
    if (d < 0.0f) d += 360.0f;
    return d - 180.0f;
}
}  // namespace

// Touchdown is judged with the ship's center still `radius` above the terrain
// line, a good 20 units above where a parked ship rests. Rather than jump it
// there (and stop it dead) in one frame, keep its motion: settle() carries
// the approach speed down into the resting depth on a damped spring — a firm
// landing dips a little past it, like the legs taking the weight — lets any
// sideways speed run out as a short slide, and eases the hull upright.
void Lander::land(const Planet& planet) {
    active = false;
    crashed = false;
    landed = true;
    liftingOff = false;
    ignition = 0.0f;
    spool = 1.0f;
    thrusting = 0.0f;
    thrustLevel = 0.0f;
    Vec2 rel = vel - planet.orbitVel;            // motion over the ground
    vel = Vec2(0, 0);
    landingOffset = Vec2(pos.x - planet.center.x, pos.y - planet.center.y);
    float d = landingOffset.length();
    if (d < 1e-6f) { settling = false; return; }
    Vec2 up = landingOffset * (1.0f / d);
    Vec2 along(-up.y, up.x);
    float angle = atan2d(up.y, up.x);
    settleHeight = d - restRadius(planet, angle, radius);
    settleSpeed = rel.dot(up);
    settleSlide = rel.dot(along);
    targetRotation = rotation + turnTo(rotation, angle + 90.0f);   // upright
    settling = true;
}

void Lander::settle(const Planet& planet, float timeScale) {
    if (!settling) return;
    // Spring: critically damped, settling in about half a second. Stepped in
    // slices so a long frame can't make it overshoot wildly.
    const float W = 0.14f;                       // stiffness, per frame
    const float SLIDE_GRIP = 0.86f;              // sideways speed kept per frame
    const float MAX_DIP = 5.0f;                  // the legs can only give so far
    int steps = (int)ceilf(timeScale / 0.5f);
    if (steps < 1) steps = 1;
    float dt = timeScale / steps;
    for (int k = 0; k < steps; k++) {
        float acc = -W * W * settleHeight - 2.0f * W * settleSpeed;
        settleSpeed += acc * dt;
        settleHeight += settleSpeed * dt;
        if (settleHeight < -MAX_DIP) { settleHeight = -MAX_DIP; if (settleSpeed < 0.0f) settleSpeed = 0.0f; }
    }
    float d = landingOffset.length();
    float angle = atan2d(landingOffset.y, landingOffset.x);
    if (d > 1e-6f) angle += (settleSlide * timeScale / d) * (180.0f / 3.14159265f);
    settleSlide *= powf(SLIDE_GRIP, timeScale);
    float r = restRadius(planet, angle, radius) + settleHeight;
    landingOffset = Vec2(cosd(angle) * r, sind(angle) * r);

    float upright = angle + 90.0f;
    targetRotation = rotation + turnTo(rotation, upright);
    float k = 0.18f * timeScale;
    rotation += (targetRotation - rotation) * (k > 1.0f ? 1.0f : k);

    if (fabsf(settleHeight) < 0.03f && fabsf(settleSpeed) < 0.01f && fabsf(settleSlide) < 0.01f &&
        fabsf(targetRotation - rotation) < 0.05f) {
        settleHeight = settleSpeed = settleSlide = 0.0f;
        rotation = targetRotation;
        r = restRadius(planet, angle, radius);
        landingOffset = Vec2(cosd(angle) * r, sind(angle) * r);
        settling = false;
    }
}

void Lander::crash() {
    active = false;
    crashed = true;
    landed = false;
    ignition = 0.0f;
    spool = 1.0f;
    thrusting = 0.0f;
    thrustLevel = 0.0f;
}

void Lander::liftOff(const Planet& planet) {
    active = true;
    crashed = false;
    landed = false;
    settling = false;
    // Rise from where the ship sits — no jump. It starts below the height at
    // which touching the ground counts as a landing, so until it has climbed
    // clear (or starts sinking back) contact is not judged; see updateClearing.
    liftingOff = true;
    // Inherit the body's orbital motion so lifting off a moving moon doesn't
    // instantly smear you across its surface.
    vel = planet.orbitVel;
    // The push starts a little over the weight here and builds (see update).
    ignition = 0.0f;
    spool = 0.0f;
    float d = (pos - planet.center).length();
    liftWeight = d > 1.0f ? planet.gravity / (d * d) : 0.0f;
}

bool Lander::ignite(float timeScale, float holdFrames) {
    if (fuel <= 0.0f) { stopIgnition(); return false; }
    thrusting = 1.0f;
    thrustLevel += (1.0f - thrustLevel) * 0.4f;
    anim += timeScale;                  // (the flame's flicker runs on it)
    fuel -= gDebug.fuelBurn * timeScale;
    if (fuel < 0.0f) fuel = 0.0f;
    ignition += timeScale;
    return ignition >= holdFrames;
}

void Lander::stopIgnition() {
    if (ignition <= 0.0f) return;
    ignition = 0.0f;
    thrusting = 0.0f;
    thrustLevel = 0.0f;
}

float Lander::flameBoost() const {
    const float FLARE = 1.0f;           // on the pad the flame is this much bigger again
    if (ignition > 0.0f) return 1.0f + FLARE * std::min(1.0f, ignition / 15.0f);
    if (active && spool < 1.0f) return 1.0f + FLARE * (1.0f - spool);
    return 1.0f;
}

void Lander::updateClearing(const Planet& planet, float altitude) {
    if (!liftingOff) return;
    Vec2 up = (pos - planet.center).normalize();
    float climb = (vel - planet.orbitVel).dot(up);
    if (altitude > radius || climb < 0.0f) liftingOff = false;
}

namespace {
// March along the beam direction until it dips below the terrain silhouette,
// so the cone visually stops at the ground. Capped at maxRange.
float beamLength(const Planet& planet, Vec2 origin, float dx, float dy, float maxRange) {
    const float step = 4.0f;
    for (float t = 0; t <= maxRange; t += step) {
        float px = origin.x + dx * t;
        float py = origin.y + dy * t;
        float ddx = px - planet.center.x;
        float ddy = py - planet.center.y;
        float d = sqrtf(ddx * ddx + ddy * ddy);
        if (d <= planet.visibleRadius(atan2d(ddy, ddx))) return t;   // the ground, or water
    }
    return maxRange;
}
}

namespace {
unsigned int g_beamRng = 7919;
float beamRand(float a, float b) {
    g_beamRng = g_beamRng * 1664525u + 1013904223u;
    return a + ((g_beamRng >> 8) * (1.0f / 16777216.0f)) * (b - a);
}
}

void Lander::updateBeam(const Planet& planet) {
    // Advance + cull existing dust every frame so released motes finish their
    // rise even just after the beam cuts out.
    for (size_t i = 0; i < beamDust.size();) {
        beamDust[i].t += beamDust[i].speed;
        if (beamDust[i].t >= 1.0f) {
            beamDust[i] = beamDust.back();
            beamDust.pop_back();
        } else {
            i++;
        }
    }

    beamOn = false;
    if (!abducting || !active) return;

    // Beam fires straight down the ship's local axis (opposite of thrust).
    float nx = -sind(rotation);
    float ny = cosd(rotation);
    float len = beamLength(planet, pos, nx, ny, gDebug.beamRange);
    beamEnd = Vec2(pos.x + nx * len, pos.y + ny * len);

    float bw = gDebug.beamWidth;
    beamPerp = Vec2(-ny, nx);  // unit axis across the beam
    beamA = pos;
    beamB = Vec2(beamEnd.x + beamPerp.x * bw, beamEnd.y + beamPerp.y * bw);
    beamC = Vec2(beamEnd.x - beamPerp.x * bw, beamEnd.y - beamPerp.y * bw);
    beamOn = true;

    // Spawn a few dust motes at the ground end each frame.
    for (int i = 0; i < 3; i++) {
        beamDust.push_back({0.0f, beamRand(0.02f, 0.045f), beamRand(-0.3f, 0.3f)});
    }
}

void Lander::drawBeam(Renderer2D& r) {
    if (!beamOn) return;
    using Color = Renderer2D::Color;
    r.setBlend(Renderer2D::Blend::Additive);

    Vec2 p = beamPerp;
    float hw = gDebug.beamWidth;
    Color clear{0.43f, 0.90f, 0.78f, 0.0f};

    // --- Outer halo: a soft teal wedge fading to nothing at the edges. ---
    {
        Color apex{0.43f, 0.90f, 0.78f, 0.10f};
        Color core{0.43f, 0.90f, 0.78f, 0.16f};
        float widen = 1.9f;
        Vec2 lw(beamEnd.x + p.x * hw * widen, beamEnd.y + p.y * hw * widen);
        Vec2 rw(beamEnd.x - p.x * hw * widen, beamEnd.y - p.y * hw * widen);
        r.triangleV(pos, apex, lw, clear, beamEnd, core);
        r.triangleV(pos, apex, beamEnd, core, rw, clear);
    }

    // --- Core cone: bright down the centerline, transparent at the edges,
    // brightening from the ship toward the ground splat. ---
    {
        Color apex{0.70f, 1.0f, 0.86f, 0.30f};
        Color core{0.80f, 1.0f, 0.90f, 0.55f};
        r.triangleV(pos, apex, beamB, clear, beamEnd, core);
        r.triangleV(pos, apex, beamEnd, core, beamC, clear);
    }

    // --- Pulsing inner core spine. ---
    {
        float pulse = 0.6f + 0.4f * sind(anim * 360.0f);
        float innerHalf = hw * 0.35f;
        Color apex{0.90f, 1.0f, 0.96f, 0.0f};
        Color core{0.92f, 1.0f, 0.97f, 0.55f * pulse};
        Vec2 il(beamEnd.x + p.x * innerHalf, beamEnd.y + p.y * innerHalf);
        Vec2 ir(beamEnd.x - p.x * innerHalf, beamEnd.y - p.y * innerHalf);
        r.triangleV(pos, apex, il, clear, beamEnd, core);
        r.triangleV(pos, apex, beamEnd, core, ir, clear);
    }

    // --- Scrolling suction stripes traveling from the ground up to the ship. ---
    {
        float scroll = std::fmod(anim * 0.02f, 1.0f);
        const int stripes = 8;
        for (int i = 0; i < stripes; i++) {
            float phase = std::fmod((float)i / stripes + scroll, 1.0f); // 0 ship -> 1 end
            float cx = pos.x + (beamEnd.x - pos.x) * phase;
            float cy = pos.y + (beamEnd.y - pos.y) * phase;
            float w = hw * phase;
            float a = 0.78f * sind(phase * 180.0f);
            r.fill(0.59f, 1.0f, 0.86f, a);
            r.line(cx + p.x * w, cy + p.y * w, cx - p.x * w, cy - p.y * w, 2.0f);
        }
    }

    // --- Layered ground splat: stacked breathing oblongs at the impact. ---
    // Ground-plane ellipse language: ~64% height/width, matching the blob
    // shadows' ~40 degree view angle.
    {
        float breath = 0.9f + 0.1f * sind(anim * 240.0f);
        for (int i = 4; i >= 1; i--) {
            float rx = hw * (0.6f + i * 0.4f) * breath;
            r.fill(0.70f, 1.0f, 0.86f, 0.10f);
            r.ellipse(beamEnd.x, beamEnd.y, rx, rx * 0.64f, 18);
        }
    }

    // --- Dust motes riding the beam up to the ship. ---
    for (const Dust& d : beamDust) {
        float remaining = 1.0f - d.t;
        float cx = beamEnd.x + (pos.x - beamEnd.x) * d.t;
        float cy = beamEnd.y + (pos.y - beamEnd.y) * d.t;
        float lateral = d.off * hw * remaining;
        r.fill(0.86f, 1.0f, 0.92f, 0.86f * remaining);
        r.circle(cx + p.x * lateral, cy + p.y * lateral, 1.0f + 1.5f * remaining, 8);
    }

    r.setBlend(Renderer2D::Blend::Normal);
}

void Lander::predictTrajectory(const std::vector<Planet>& planets, int frameIdx,
                               std::vector<Vec2>& out, Encounter& enc) const {
    out.clear();
    enc = Encounter{};
    const float dt = 1.0f;        // one frame-unit per substep (matches the sim)
    const int steps = 320;        // recorded points
    const int subStride = 14;     // ~4500 frame-units of horizon -> wraps an orbit

    // Snapshot the bodies and march them along their (kinematic, circular)
    // orbits together with the ship, so the path is where the ship will
    // actually be relative to worlds that are themselves moving. Each body's
    // orbit direction is advanced by a fixed rotation per step (no trig in the
    // loop). Parents precede children in the vector, so one pass per step
    // rebuilds every center.
    const int MAXB = 16;
    int n = (int)planets.size();
    if (n > MAXB) n = MAXB;
    Vec2 c[MAXB], bv[MAXB], dir[MAXB];
    float rotC[MAXB], rotS[MAXB], minD[MAXB];
    // (The ship is carried with a world it is beside: see gravityAt. How far
    // each world's carrying reaches, whether it is a moon, and, for the
    // worlds the ship is near, what carries them: worked out afresh at every
    // recorded point, which is often enough for a thing that changes slowly.)
    float reach[MAXB], nearReach[MAXB], dNow[MAXB], share[MAXB];
    bool moon[MAXB], near[MAXB];
    Vec2 carry[MAXB];
    static_assert(MAXB <= CARRY_MAX, "carryShares looks at CARRY_MAX bodies");
    for (int i = 0; i < n; i++) {
        const Planet& pl = planets[i];
        reach[i] = reachOf(planets, n, i);
        moon[i] = isMoon(planets, n, i);
        near[i] = false;
        c[i] = pl.center;
        bv[i] = pl.orbitVel;
        dir[i] = Vec2(cosd(pl.orbitAngle), sind(pl.orbitAngle));
        bool moving = pl.orbitParent >= 0 && pl.orbitParent < n && !pl.orbitPinned;
        float w = moving ? pl.orbitSpeed * DEG2RAD * dt : 0.0f;
        rotC[i] = cosf(w);
        rotS[i] = sinf(w);
        minD[i] = 1e30f;
    }
    bool useFrame = frameIdx >= 0 && frameIdx < n;
    Vec2 frame0 = useFrame ? c[frameIdx] : Vec2(0, 0);

    Vec2 sp = pos, sv = vel;
    out.push_back(sp);   // anchor the line at the ship itself
    // Don't terminate on a body we start inside the bounding radius of (e.g.
    // just after lift-off); only stop once we've left it and re-entered.
    bool outside = true;
    for (int i = 0; i < n; i++) {
        if (dist(sp.x, sp.y, c[i].x, c[i].y) <= planets[i].baseRadius) outside = false;
    }

    auto framePoint = [&](Vec2 world) {
        return useFrame ? world - c[frameIdx] + frame0 : world;
    };

    auto centerNow = [&](int i) { return c[i]; };
    for (int i = 0; i < steps; i++) {
        bool anyNear = false;
        for (int b = 0; b < n; b++) {
            near[b] = reach[b] > 0.0f && dist(sp.x, sp.y, c[b].x, c[b].y) < reach[b] * CARRY_FAR * 1.25f;
            nearReach[b] = near[b] ? reach[b] : 0.0f;
            if (near[b]) { carry[b] = carryOf(planets, n, centerNow, b); anyNear = true; }
        }
        for (int s = 0; s < subStride; s++) {
            // Advance the bodies one step along their orbits.
            for (int b = 0; b < n; b++) {
                const Planet& pl = planets[b];
                if (pl.orbitParent < 0 || pl.orbitParent >= n) continue;
                Vec2 d0 = dir[b];
                dir[b] = Vec2(d0.x * rotC[b] - d0.y * rotS[b], d0.x * rotS[b] + d0.y * rotC[b]);
                Vec2 nc = c[pl.orbitParent] + dir[b] * pl.orbitRadius;
                bv[b] = (nc - c[b]) * (1.0f / dt);
                c[b] = nc;
            }

            // Gravity from every body at its current position.
            Vec2 g(0, 0);
            float airDensity = 0.0f;
            Vec2 airVel(0, 0);
            for (int b = 0; b < n; b++) {
                const Planet& pl = planets[b];
                float dx = c[b].x - sp.x, dy = c[b].y - sp.y;
                float distSq = dx * dx + dy * dy;
                if (distSq < 1.0f) distSq = 1.0f;
                float d = sqrtf(distSq);
                dNow[b] = d;
                float f = pl.gravity / distSq;
                g.x += dx / d * f;
                g.y += dy / d * f;
                // Same linear density falloff as Planet::atmosphericDensity,
                // against the body's predicted position.
                float thick = pl.atmosphereThickness();
                if (thick > 0.0f && d < pl.baseRadius + thick) {
                    float alt = d - pl.baseRadius;
                    float dens = (alt <= 0 ? 1.0f : 1.0f - alt / thick) * pl.look.dragScale;
                    if (dens > airDensity) { airDensity = dens; airVel = bv[b]; }
                }
            }
            if (anyNear) {
                carryShares(n, dNow, nearReach, moon, share);
                for (int b = 0; b < n; b++)
                    if (share[b] > 0.0f) g += carry[b] * share[b];
            }
            sv += g * dt;
            if (airDensity > 0) {
                float f = 1.0f - gDebug.atmosphereDrag * airDensity * dt;
                if (f < 0) f = 0;
                sv = airVel + (sv - airVel) * f;
            }
            float speedSq = sv.lengthSq();
            if (speedSq > TOP_SPEED * TOP_SPEED) sv *= TOP_SPEED / sqrtf(speedSq);
            sp += sv * dt;

            bool insideAny = false;
            for (int b = 0; b < n; b++) {
                const Planet& pl = planets[b];
                float d = dist(sp.x, sp.y, c[b].x, c[b].y);
                // Closest pass to every body other than the reference one:
                // the caller draws a ghost of the best one, so the player can
                // see WHERE a moving world will be when the ship gets there.
                if (b != frameIdx && !pl.isSun && d < minD[b]) {
                    minD[b] = d;
                    float reach = pl.baseRadius * 6.0f;
                    float score = d / pl.baseRadius;
                    if (d < reach && (enc.body < 0 || enc.body == b || score < enc.score)) {
                        enc.body = b;
                        enc.score = score;
                        enc.distance = d;
                        enc.bodyPos = framePoint(c[b]);
                        enc.shipPos = framePoint(sp);
                    }
                }
                // Beyond this radius the path can't possibly touch terrain, so
                // we skip the surfaceRadius() lookup. That keeps the long
                // horizon affordable.
                if (d <= pl.baseRadius + pl.noiseIntensity * 3.5f) {
                    float surf = pl.isSun ? pl.baseRadius : pl.visibleRadius(
                        atan2d(sp.y - c[b].y, sp.x - c[b].x));
                    if (outside && d <= surf) {
                        out.push_back(framePoint(sp));
                        if (b != frameIdx && !pl.isSun) {
                            enc.body = b;
                            enc.impact = true;
                            enc.score = 0.0f;
                            enc.distance = d;
                            enc.bodyPos = framePoint(c[b]);
                            enc.shipPos = framePoint(sp);
                        }
                        return;
                    }
                }
                if (d <= pl.baseRadius) insideAny = true;
            }
            if (!insideAny) outside = true;
        }
        out.push_back(framePoint(sp));
    }
}

void Lander::draw(Renderer2D& r) {
    r.pushMatrix();
    r.translate(pos.x + bob.x, pos.y + bob.y);
    r.scale(SCALE);
    r.rotate(rotation);

    // Thrust flame first so the hull sits on top of it. With the exhaust
    // simulated as a fluid (the `plume` knob; main.cpp's updatePlume) the
    // flame and smoke are the gas itself, drawn before the ship: all the
    // hull adds is the white-hot throat of the nozzle. With it off, the old
    // additive plasma cone. Either way a short flame, red-orange or blue.
    const float boost = flameBoost();
    // The flame's colours, red-orange or blue (gDebug.flameBlue).
    const float fb = std::clamp(gDebug.flameBlue, 0.0f, 1.0f);
    auto flame = [&](float r0, float g0, float b0, float r1, float g1, float b1, float a) {
        r.fill(r0 + (r1 - r0) * fb, g0 + (g1 - g0) * fb, b0 + (b1 - b0) * fb, a);
    };
    if (burning() && gDebug.plume > 0.0f) {
        r.setBlend(Renderer2D::Blend::Additive);
        float bloom = (0.9f + 0.1f * sind(anim * 300.0f)) * (0.6f + 0.4f * boost);
        flame(1.0f, 0.62f, 0.26f, 0.45f, 0.72f, 1.0f, 0.14f);
        r.circle(0, 21, 5.0f * bloom);
        flame(1.0f, 0.86f, 0.58f, 0.75f, 0.88f, 1.0f, 0.40f);
        r.triangle(-2.6f, 19, 0, 19 + 7.0f * bloom, 2.6f, 19);
        r.setBlend(Renderer2D::Blend::Normal);
    } else if (burning()) {
        r.setBlend(Renderer2D::Blend::Additive);
        float flicker = 0.78f + 0.22f * sind(anim * 180.0f);
        float len = 26.0f * flicker * boost;
        float bloom = (0.9f + 0.1f * sind(anim * 300.0f)) * (0.6f + 0.4f * boost);
        flame(1.0f, 0.55f, 0.16f, 0.22f, 0.48f, 1.0f, 0.20f);
        r.circle(0, 19, 9 * bloom);
        flame(1.0f, 0.75f, 0.35f, 0.50f, 0.78f, 1.0f, 0.27f);
        r.circle(0, 19, 5 * bloom);
        flame(0.90f, 0.27f, 0.08f, 0.10f, 0.28f, 0.96f, 0.24f);
        r.triangle(-6.5f, 18, 0, 18 + len, 6.5f, 18);
        flame(1.0f, 0.59f, 0.16f, 0.40f, 0.72f, 1.0f, 0.34f);
        r.triangle(-3.8f, 18, 0, 18 + len * 0.85f, 3.8f, 18);
        flame(1.0f, 0.88f, 0.58f, 0.78f, 0.90f, 1.0f, 0.42f);
        r.triangle(-2.0f, 18, 0, 18 + len * 0.55f, 2.0f, 18);
        r.setBlend(Renderer2D::Blend::Normal);
    }

    // Hull silhouette (narrow lens + nose spike + engine block) and swept wings,
    // straight from drawShipBody()'s point lists.
    const Vec2 hull[] = {
        {0, -37}, {-4, -29}, {-8, -18}, {-10, -6}, {-10, 6},
        {-12, 16}, {-12, 22}, {12, 22}, {12, 16}, {10, 6},
        {10, -6}, {8, -18}, {4, -29}
    };
    const Vec2 wingL[] = {{-8, -2}, {-34, 17}, {-30, 21}, {-11, 14}};
    const Vec2 wingR[] = {{8, -2}, {34, 17}, {30, 21}, {11, 14}};

    // Dark alien metal; the wings and the bevel carry the player's colour.
    r.fill(livery.wing[0], livery.wing[1], livery.wing[2], 1.0f);
    r.convexPolygon(wingL, 4);
    r.convexPolygon(wingR, 4);

    r.fill(12.0f / 255.0f, 24.0f / 255.0f, 32.0f / 255.0f, 1.0f);
    // The hull is non-convex (nose spike), so fan it from a hub on the body axis.
    r.fanPolygon(0, -2, hull, 13, true);

    // Beveled crown highlight down the lit side.
    const Vec2 crown[] = {{0, -34}, {-6, -18}, {-7, -4}, {-6, 10}, {-2, 13}, {0, -6}};
    r.fill(livery.crown[0], livery.crown[1], livery.crown[2], 1.0f);
    r.convexPolygon(crown, 6);

    // Glowing accents (additive): energy core, cockpit, engine glow. The
    // core and cockpit are in the player's colour (livery.h).
    r.setBlend(Renderer2D::Blend::Additive);
    float pulse = 0.5f + 0.12f * sind(anim * 300.0f);
    const Livery& lv = livery;
    r.fill(lv.glow[0], lv.glow[1], lv.glow[2], 0.55f * pulse);
    r.circle(0, -4, 9);
    r.fill(lv.hot[0], lv.hot[1], lv.hot[2], 0.85f);
    r.circle(0, -4, 2.5f);
    r.fill(lv.bright[0], lv.bright[1], lv.bright[2], 0.7f);
    r.circle(0, -21, 4);
    r.fill(lv.hot[0], lv.hot[1], lv.hot[2], 0.8f);
    r.circle(0, -21, 1.8f);
    if (thrustLevel > 0.01f) {
        r.fill(0.5f, 0.8f, 1.0f, 0.5f * thrustLevel);
        r.circle(0, 20, 12);
    }
    r.setBlend(Renderer2D::Blend::Normal);

    r.popMatrix();
}
