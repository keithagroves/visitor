#include "serpent.h"
#include "../world/nearfield.h"
#include <algorithm>
#include <cmath>

// Sea serpents: how one swims (a small state machine: no gravity, keeping to
// deep water and off the rock) and how it is drawn — flat shapes: a tapering
// chain of dark body with a paler back, a row of fins, a wedge of a head. Its
// eyes light up ember only for the tell and the lunge.
namespace {

constexpr float CIRCLE_SPEED = 2.5f;        // world units / frame (a swimmer makes about 2)
constexpr float CIRCLE_AT = 170.0f;         // how far off it circles
constexpr float WINDUP_TIME = 0.6f;         // rearing back before a lunge: the tell
constexpr float LUNGE_SPEED = 6.4f;
constexpr float LUNGE_TIME = 0.75f;
constexpr float LUNGE_FROM = 240.0f;        // only lunges from this close
constexpr float RETREAT_SPEED = 3.6f;
constexpr float RETREAT_TIME = 1.9f;
constexpr float STAGGER_TIME = 0.45f;
constexpr float DIE_TIME = 1.1f;
constexpr float LEAVE_TIME = 1.3f;
constexpr float LOSE_INTEREST = 6.0f;       // seconds with nobody in the water before it goes

Vec2 unit(Vec2 v, Vec2 otherwise) {
    float l = v.length();
    return l > 1e-3f ? v * (1.0f / l) : otherwise;
}

}  // namespace

bool Serpent::swims(const Planet& p, Vec2 at) {
    Vec2 w = p.center + at;
    return p.waterDepth(w) > RADIUS + 6.0f && p.rockAt(w) < -RADIUS - 2.0f;
}

void Serpent::spawn(Vec2 at, unsigned int s) {
    local = at;
    vel = Vec2(0, 0);
    // Laid out behind it, round the world.
    Vec2 up = unit(at, Vec2(0, -1)), back = Vec2(-up.y, up.x) * ((s & 2u) ? 1.0f : -1.0f);
    for (int i = 0; i < JOINTS; i++) joint[i] = at + back * (JOINT * (float)i);
    state = State::Circling;
    t = 0.0f;
    hp = HP;
    flash = 0.0f;
    idle = 0.0f;
    circleFor = 2.2f + (float)((s >> 8) % 100u) * 0.02f;
    turn = (s & 1u) ? 1.0f : -1.0f;
    bitten = false;
    swingHit = -1;
    seed = s;
}

void Serpent::leave() {
    if (!alive()) return;
    state = State::Leaving;
    t = 0.0f;
}

bool Serpent::hit(Vec2 dir) {
    if (!hittable()) return false;
    hp -= 1;
    flash = 1.0f;
    vel = dir * 3.2f;
    t = 0.0f;
    state = hp <= 0 ? State::Dying : State::Staggered;
    return hp <= 0;
}

// Turn toward `want` and go, keeping to the water: a step that would leave it
// (or meet the rock) is tried along the ground and then up or down instead,
// and failing those it turns back the way it came.
void Serpent::swim(const Planet& p, Vec2 want, float speed, float timeScale) {
    vel = vel + (want * speed - vel) * std::min(1.0f, 0.085f * timeScale);
    Vec2 step = vel * timeScale;
    Vec2 up = unit(local, Vec2(0, -1)), along(-up.y, up.x);
    if (swims(p, local + step)) {
        local = local + step;
    } else if (swims(p, local + along * step.dot(along))) {
        local = local + along * step.dot(along);
        vel = along * vel.dot(along) - up * 0.6f;                 // and down a little: it was the surface, most likely
    } else if (swims(p, local + up * step.dot(up))) {
        local = local + up * step.dot(up);
        vel = up * vel.dot(up);
    } else {
        vel = vel * -0.6f;
        turn = -turn;
    }
    trail();
}

void Serpent::trail() {
    // Its body follows, each point drawn after the one ahead.
    Vec2 up = unit(local, Vec2(0, -1)), along(-up.y, up.x);
    joint[0] = local;
    for (int i = 1; i < JOINTS; i++) {
        Vec2 d = joint[i] - joint[i - 1];
        joint[i] = joint[i - 1] + unit(d, along) * JOINT;
    }
}

bool Serpent::update(const Planet& p, const Senses& s, float dt, float timeScale) {
    if (state == State::Gone) return false;
    t += dt;
    flash = std::max(0.0f, flash - dt / 0.25f);
    Vec2 up = unit(local, Vec2(0, -1)), along(-up.y, up.x);
    Vec2 to = s.player - local;
    float d = to.length();

    if (alive()) {
        idle = s.hunting ? 0.0f : idle + dt;
        if (idle > LOSE_INTEREST) leave();
    }

    switch (state) {
    case State::Circling: {
        // Round whoever is in the water, some way off, and below them
        // rather than above: it comes up from the deep.
        Vec2 centre = s.hunting ? s.player : local + along * (60.0f * turn);
        Vec2 from = unit(local - centre, along);
        Vec2 round(-from.y * turn, from.x * turn);
        Vec2 want = unit(round + from * ((CIRCLE_AT - (local - centre).length()) / 90.0f) - up * 0.25f, round);
        swim(p, want, CIRCLE_SPEED, timeScale);
        if (s.hunting && t > circleFor && d < LUNGE_FROM && d > 60.0f) {
            state = State::Windup;
            t = 0.0f;
            lungeDir = unit(to, along);
        }
        break;
    }
    case State::Windup:
        // Still, drawn back a little along the line it will take.
        lungeDir = unit(to, lungeDir);
        swim(p, lungeDir * -1.0f, 0.5f, timeScale);
        if (t > WINDUP_TIME) {
            state = State::Lunging;
            t = 0.0f;
            bitten = false;
            vel = lungeDir * LUNGE_SPEED;
        }
        break;
    case State::Lunging:
        swim(p, lungeDir, LUNGE_SPEED, timeScale);
        if (t > LUNGE_TIME || bitten) {
            state = State::Retreating;
            t = 0.0f;
        }
        break;
    case State::Retreating:
        // Off and down, then round again.
        swim(p, unit(to * -1.0f - up * 0.5f, along), RETREAT_SPEED, timeScale);
        if (t > RETREAT_TIME) {
            state = State::Circling;
            t = 0.0f;
            circleFor = 1.6f + (float)((seed >> 4) % 100u) * 0.02f;
        }
        break;
    case State::Staggered:
        swim(p, unit(vel, along), 0.0f, timeScale);
        if (t > STAGGER_TIME) {
            state = State::Retreating;
            t = 0.0f;
        }
        break;
    case State::Dying:
        // It goes limp and sinks.
        swim(p, up * -1.0f, 0.7f, timeScale);
        if (t > DIE_TIME) state = State::Gone;
        break;
    case State::Leaving:
        swim(p, unit(to * -1.0f - up, along), RETREAT_SPEED, timeScale);
        if (t > LEAVE_TIME) state = State::Gone;
        break;
    default:
        break;
    }
    return state == State::Lunging && !bitten;
}

void Serpent::draw(Renderer2D& r, const Planet& p, const float body[3], const float shade[3], float time) const {
    if (state == State::Gone) return;
    float alpha = 1.0f;
    if (state == State::Dying) alpha = std::max(0.0f, 1.0f - t / DIE_TIME);
    if (state == State::Leaving) alpha = std::max(0.0f, 1.0f - t / LEAVE_TIME);
    const float white[3] = {1.0f, 0.95f, 0.85f};
    auto tone = [&](const float c[3], float k) {
        r.fill((c[0] + (white[0] - c[0]) * flash) * k, (c[1] + (white[1] - c[1]) * flash) * k,
               (c[2] + (white[2] - c[2]) * flash) * k, alpha);
    };
    // Where a point of it is drawn, with the swimming wave run down its body.
    float wave = state == State::Dying ? 0.0f : 1.0f;
    auto at = [&](int i) {
        Vec2 q = joint[i];
        Vec2 up = unit(q, Vec2(0, -1));
        Vec2 dir = unit(joint[i > 0 ? i - 1 : 0] - joint[i < JOINTS - 1 ? i + 1 : JOINTS - 1], Vec2(-up.y, up.x));
        Vec2 side(-dir.y, dir.x);
        float sway = sinf(time * 1.5f - (float)i * 0.75f + (float)(seed % 60u)) * 3.4f * wave * std::min(1.0f, (float)i / 3.0f);
        return p.center + q + side * sway - up * NearField::WALK_DROP;
    };
    // How thick it is along its length: a neck, a belly a third of the way down, a tail to a point.
    auto girth = [](int i) {
        float u = (float)i / (float)(JOINTS - 1);
        return 2.2f + 6.8f * sinf(3.14159265f * powf(1.0f - u, 0.75f)) * (0.55f + 0.45f * (1.0f - u));
    };
    Vec2 pts[JOINTS];
    for (int i = 0; i < JOINTS; i++) pts[i] = at(i);
    Vec2 up = unit(local, Vec2(0, -1));
    // From the tail forward, so the head lies over the body: for each stretch
    // a fin on its back, the dark body, and a paler back along its upper side.
    for (int i = JOINTS - 1; i >= 1; i--) {
        Vec2 a = pts[i], b = pts[i - 1];
        Vec2 dir = unit(b - a, Vec2(1, 0)), side(-dir.y, dir.x);
        if (side.dot(up) < 0.0f) side = side * -1.0f;             // its back is its upper side
        float ga = i == JOINTS - 1 ? 0.6f : girth(i), gb = girth(i - 1);
        if (i % 2 == 0 && i < JOINTS - 2 && i > 1) {
            tone(shade, 0.85f);
            Vec2 m = (a + b) * 0.5f;
            r.triangle(a.x + side.x * ga * 0.6f, a.y + side.y * ga * 0.6f, b.x + side.x * gb * 0.6f, b.y + side.y * gb * 0.6f,
                       m.x + side.x * (gb + 6.5f) - dir.x * 4.0f, m.y + side.y * (gb + 6.5f) - dir.y * 4.0f);
        }
        tone(shade, 1.0f);
        r.quad(a.x - side.x * ga, a.y - side.y * ga, a.x + side.x * ga, a.y + side.y * ga,
               b.x + side.x * gb, b.y + side.y * gb, b.x - side.x * gb, b.y - side.y * gb);
        r.circle(b.x, b.y, gb, 12);
        tone(body, 1.0f);
        r.quad(a.x + side.x * ga * 0.15f, a.y + side.y * ga * 0.15f, a.x + side.x * ga * 0.85f, a.y + side.y * ga * 0.85f,
               b.x + side.x * gb * 0.85f, b.y + side.y * gb * 0.85f, b.x + side.x * gb * 0.15f, b.y + side.y * gb * 0.15f);
    }
    // The head: a wedge along the way it is going, jaws open for the tell and the lunge.
    Vec2 head = pts[0];
    Vec2 dir = unit(pts[0] - pts[1], Vec2(1, 0)), side(-dir.y, dir.x);
    if (side.dot(up) < 0.0f) side = side * -1.0f;
    float open = state == State::Windup ? std::min(1.0f, t / (WINDUP_TIME * 0.5f)) : (state == State::Lunging ? 1.0f : 0.0f);
    float g = girth(0) + 1.5f, len = 17.0f;
    Vec2 tip = head + dir * len;
    tone(shade, 1.0f);
    r.circle(head.x, head.y, g, 14);
    // Lower jaw, dropping open.
    Vec2 low = tip - side * (g * (0.25f + 1.1f * open));
    r.triangle(head.x - side.x * g, head.y - side.y * g, head.x + dir.x * 3.0f, head.y + dir.y * 3.0f, low.x, low.y);
    // Upper jaw and brow.
    Vec2 high = tip + side * (g * (0.20f + 0.45f * open));
    tone(body, 1.0f);
    r.triangle(head.x + side.x * g, head.y + side.y * g, head.x - side.x * g * 0.1f, head.y - side.y * g * 0.1f, high.x, high.y);
    // The eye: pale, ember for the tell and the lunge.
    Vec2 eye = head + dir * 4.5f + side * (g * 0.45f);
    if (open > 0.0f) {
        r.fill(1.0f, 0.42f, 0.18f, alpha * (0.35f + 0.25f * open));
        r.circle(eye.x, eye.y, 5.0f, 12);
        r.fill(1.0f, 0.62f, 0.30f, alpha);
    } else {
        r.fill(0.86f, 0.90f, 0.84f, alpha);
    }
    r.circle(eye.x, eye.y, 2.3f, 10);
}
