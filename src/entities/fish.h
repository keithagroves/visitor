#pragma once

#include <vector>
#include "../math/vecmath.h"
#include "../graphics/renderer2d.h"
#include "../world/planet.h"

// Fish: what lives in a world's water. (The user, 2026-12-02: "Let's add
// fish in that water bodies.") Every pond, lake and sea deep enough to cover
// them has schools of small ones, a handful each, swimming back and forth
// along their stretch of it one behind the other, rising and sinking as they
// go; deep water has the odd big one as well, on its own. They keep clear of
// whoever is in the water with them (a swimmer, a floating ship, a sea
// serpent): round them where the water is deep enough, and where it is not,
// hanging back and then darting past. Now and then a small one leaps clear
// of the surface and falls back in. Each world has its own kind: a build and colours from the
// world's seed and its water.
//
// Nothing is kept from frame to frame. The world is ruled into stretches
// (CELL), a stretch of water may have a school, and where each fish is
// follows from the clock, so everyone at a pond sees the same fish in the
// same places, and nothing is sent online. Keeping clear is a push away from
// whatever is near, worked out the same way each frame. They are scenery:
// nothing eats them and nothing catches them, yet.
namespace Fish {

// A world's own kind of fish.
struct Kind {
    float len = 11.0f;          // a small one, nose to the root of its tail (world units)
    float deep = 0.4f;          // how deep its body is, as a share of its length
    float tail = 1.0f;          // how big its tail fin is
    bool  forked = false;       // ...and whether it is forked
    float fin = 0.7f;           // its back fin
    bool  band = false;         // a band of the fins' colour behind its head
    float back[3] = {0.9f, 0.5f, 0.3f};    // its back and sides...
    float belly[3] = {1.0f, 0.9f, 0.8f};   // ...its belly...
    float fins[3] = {0.6f, 0.3f, 0.2f};    // ...its fins and its eye
};
Kind kind(const Planet& p);

struct View {
    Vec2 focus;                 // the middle of the view (world)
    float reach = 600.0f;       // from there to its far corner (world units)
    float px = 1.0f;            // world units to a pixel
    float light[3] = {1, 1, 1}; // the hour's light
    double clock = 0.0;         // seconds, the shared clock
    float dt = 1.0f / 60.0f;    // seconds since the last frame (for catching the moment one breaks the surface)
    float amount = 1.0f;        // how many schools (1 = as tuned, 0 = none)
    float alpha = 1.0f;
};
// Something they keep clear of: where (planet-local), how far off, and how
// fast it is going over the ground (units a second: a fish it drives ahead
// of it turns to face the way it is driven).
struct Threat { Vec2 local; float reach; Vec2 vel; };
// One broke the surface this frame, going out or coming back in: where
// (planet-local, on the surface) and how big a splash.
struct Splash { Vec2 local; float size; };

// Draw the fish in sight, on the walking line as a swimmer is (so the
// water's tint falls on them alike). Appends to `splashes` where any broke
// the surface. Returns how many were drawn; `inAir`, how many of them were
// out of the water; `closest`, how near the nearest of those in it is to the
// first of the threats (-1 with no threat or no fish).
int draw(Renderer2D& r, const Planet& p, const View& v, const Threat* threats, int nThreats,
         std::vector<Splash>* splashes, int* inAir = nullptr, float* closest = nullptr);

// The angle of the home of the school nearest to an angle round the world
// (degrees), or -1000 if the world has none. `big`: the nearest big one
// instead.
float nearest(const Planet& p, float angleDeg, float amount = 1.0f, bool big = false);

}  // namespace Fish
