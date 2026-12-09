#pragma once

#include "planet.h"
#include "nearfield.h"
#include "../graphics/renderer2d.h"

// The infestation (docs/gameplay.md, *Infested worlds*): the enemy in the
// galaxy. A growth that has taken some worlds: it roots in the ground as a handful of
// NESTS, each a dark swollen heart with lit sacs on it and roots creeping out
// along the ground either side, and it turns the world's sky a sick green.
// Cut every nest out with the blade and the sky comes back to what it was;
// the people of that world thank you for it.
//
// This module knows which worlds it has, where the nests stand, how they look
// and what they do to the sky (Planet::look is the world's own look, kept in
// Planet::lookClean, pulled toward the sick one by Planet::sick). The fight
// is the game's (main.cpp, "Infested worlds"): the nests' brood, their bursts, the
// blade's cuts, what a freed world gives.
//
// Which worlds: decided from the system's seed alone, after the generator has
// made its draws, so every world is exactly what it was before there was an
// infestation and everyone agrees which ones it has. Never the home world of a
// system, never a world without air (the sky is the sign).
namespace Infestation {

// Cuts of the blade a nest takes.
constexpr int HP = 10;
// The beam leaves the ground under a living nest alone (it stands on the
// terrain's outline, like a trading post).
constexpr float NO_DIG = 95.0f;
// How far its roots creep along the ground either side.
constexpr float ROOTS = 280.0f;
// Where the blade has to reach: the heart's middle is this far above the
// ground it stands on, and it is about this big (at size 1).
constexpr float HEART_UP = 30.0f, HEART_R = 24.0f;

// The planets of a system the infestation has, a bit a planet counting out from
// the star (`kinds`: Planet::archetype of each, 6 = no air). About three
// worlds in ten that it could have; system 1, where everyone starts, always
// has one next door.
unsigned int slots(unsigned int systemSeed, const int* kinds, int count, int homeSlot);

// Root the nests on a world the infestation has (from the world's own seed), keep
// its clean look, and turn its sky. Once, after Planet::generate.
void take(Planet& p);

// A nest's foot on the ground (physical: on the terrain line), and the middle
// of its heart (what the blade cuts), both world space.
Vec2 ground(const Planet& p, const Planet::Nest& n);
Vec2 heart(const Planet& p, const Planet::Nest& n);
float radius(const Planet::Nest& n);

int alive(const Planet& p);
// The living nest nearest a world point along the ground: its index (-1 if
// none is left) and, in `along`, how far (+ = the way angles grow).
int nearest(const Planet& p, Vec2 world, float* along);
// Would a bite of the beam (a circle, world space) cut under a living nest?
bool blocksDig(const Planet& p, Vec2 world, float radius);

// Per frame, for every world (cheap): flashes and dying nests run on, and
// the sky eases to where the nests left have it (`on` false: as if there were
// no infestation, the debug panel's knob).
void update(Planet& p, float dt, bool on);

// Put the sky and the dead nests where they end up, at once: after nests
// were cut out while nobody watched (a remembered system, the server's log).
void settle(Planet& p, bool on);

// Draw the nests in view. Inside an active world-space batch, with the
// trading posts (behind whoever walks past). `glowOnly`: nothing but what is
// lit, for drawing again over night's dark.
void draw(Renderer2D& r, const Planet& p, const NearField::Frame& f, bool glowOnly = false);

}  // namespace Infestation
