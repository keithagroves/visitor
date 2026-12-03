#pragma once

#include "../math/vecmath.h"
#include "../graphics/renderer2d.h"
#include "../world/planet.h"

// A sea serpent: what hunts a swimmer in deep water. (The user's note,
// 2026-11-30: "Sea Monsters in the water.") It lives only where the water is
// deep enough to hide it — a sea or a big lake, never a pond — and never
// leaves it: get out of the water and it cannot follow.
//
// It circles whoever is swimming, some way off and mostly below them, then
// stops and rears back (the tell: jaws open, eyes flaring) and lunges
// straight at where they were. A lunge that connects bites the suit; either
// way it swims off, comes round, and tries again. Three cuts of the blade
// kill it.
//
// A head and a chain of body points drawn after it, planet-local like the
// crawler and the bat. It swims — no gravity — and keeps to water clear of the
// rock (Planet::waterDepth, Planet::rockAt). Spawning, the bite and the blade
// are the caller's (main.cpp).
class Serpent {
public:
    enum class State { Circling, Windup, Lunging, Retreating, Staggered, Dying, Leaving, Gone };

    static constexpr float RADIUS = 9.0f;       // its head, for the rock, hits and bites
    static constexpr int   HP     = 3;          // cuts to kill one
    static constexpr int   JOINTS = 15;         // the head, and the points of its body behind it
    static constexpr float JOINT  = 9.5f;       // apart

    struct Senses {
        Vec2 player;             // the player's chest (physical, planet-local)
        bool hunting = false;    // someone is in the water to go after
    };

    // Could its head be at a point? In water deep enough to cover it, clear of the rock.
    static bool swims(const Planet& p, Vec2 local);

    void spawn(Vec2 at, unsigned int seed);

    // One step. Returns true while it is lunging and has not bitten yet (the
    // caller tests the bite and then calls `bit()`).
    bool update(const Planet& p, const Senses& s, float dt, float timeScale);
    void bit() { bitten = true; }
    // A cut, pushing along `dir` (unit, planet-local). True if it died.
    bool hit(Vec2 dir);
    // Swim off and fade (nobody left in the water).
    void leave();
    // Lay the body after the head (each point drawn after the one ahead):
    // swimming does it; a copy shown for another player (main.cpp) does it
    // itself.
    void trail();

    bool alive() const { return state != State::Gone && state != State::Dying && state != State::Leaving; }
    bool gone() const { return state == State::Gone; }
    bool hittable() const { return alive(); }
    float radius() const { return RADIUS; }

    // Drawn on the walking line (NearField::WALK_DROP below where it is), as
    // the swimmer is, so the water's tint falls on both alike.
    void draw(Renderer2D& r, const Planet& p, const float body[3], const float shade[3], float time) const;

    Vec2  local, vel;           // its head
    Vec2  joint[JOINTS];        // joint[0] is the head
    State state = State::Gone;
    float t = 0.0f;             // seconds in the current state
    int   hp = HP;
    float flash = 0.0f;         // just cut
    float idle = 0.0f;          // seconds with nobody to hunt
    float circleFor = 3.0f;     // seconds of circling before the next lunge
    float turn = 1.0f;          // which way round it circles
    bool  bitten = false;
    int   swingHit = -1;        // the last swing that hit it
    unsigned int seed = 1;
    int   netId = 0;            // which of its owner's it is, online (main.cpp, Net: foes)

private:
    void swim(const Planet& p, Vec2 want, float speed, float timeScale);
    Vec2 lungeDir;
};
