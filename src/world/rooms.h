#pragma once

#include "planet.h"
#include "../graphics/renderer2d.h"

// Rooms: the boxes players build to live in (docs/gameplay.md, *Rooms*).
//
// A room is a Planet::Room: a box of wall with a doorway at each end, put on
// the ground, into it, or against another of its owner's rooms (side by side
// their doorways meet; one on top of another makes a tower). Its walls are
// part of the world's rock for everything that walks (Planet::rockAt). This
// module is the rest of what a room is as a THING: the space it clears out of
// the ground, where a new one may go, and how one looks. Who owns it, what it
// costs, what it does for whoever is inside and how it is shared online are
// the game's (main.cpp, "Rooms").
namespace Rooms {

// A room does not dig for itself: it goes where there is space for it (the
// user, 2026-11-30: "You should have to dig out the space for a structure
// underground"). `clear`: how much of its inside is open, 0..1. It may be
// put up once nearly all of it is (the game's rule), and then the scraps
// left in its corners are trimmed away, or they would be lumps of rock
// inside the room: `bites` are the bites (Planet::dig) that do it,
// planet-local centres, each BITE in radius. Returns how many (at most
// `max`: 40 holds them).
constexpr float BITE = 15.0f;
int bites(const Planet::Room& room, Vec2* out, int max);
float clear(const Planet& p, const Planet::Room& room);

// The way through between a room and the one standing on it: the bites
// (PASS in radius, planet-local centres, two of them) that clear whatever
// rock is left in the thickness of the two floors where the trapdoor is. In
// the ground a skin of it is left there, thin, but enough to stop a body.
constexpr float PASS = 13.0f;
int passage(const Planet::Room& lower, Vec2* out);

// Is its roof under the ground line (measured where the ground was before
// anything was dug)? Then nothing that walks the surface can get at it.
bool buried(const Planet& p, const Planet::Room& room);

// Would these two take up the same space? (Touching is not overlapping.)
bool overlap(const Planet::Room& a, const Planet::Room& b);

// Where a room aimed at `near` (planet-local) would go if it were built
// against `to`: beside it, on it or under it, whichever is nearest.
Planet::Room beside(const Planet::Room& to, Vec2 near);

// What is on screen, and in what light.
struct View {
    Vec2 focus;              // the middle of the view (world)
    float reach = 1000;      // how far from it anything can be seen
    float light[3] = {1, 1, 1};   // the hour's light on the ground
    float time = 0;
    float below = 0;         // 0..1: the player is down under the ground (the buried rooms show to them)
    float alpha = 1;         // the fade of everything that stands on the ground
};
// Every room in view. A room is shut to the eye from outside: plating, a
// porthole with the lamp behind it. To whoever is in it, or in a room joined
// to it, it opens as a cross-section (Room::open, 0..1, the game's): back
// wall, lamp, crate, ladder. Two layers, inside an active world-space batch:
// Behind (the inside and the walls round it) before whatever stands in the
// rooms, Front (the face, as far as it is shut) after them, so it hides
// who is in a room you are not.
enum class Layer { Behind, Front };
void draw(Renderer2D& r, const Planet& p, const View& v, Layer layer);
// Where one would go: an outline, green if it may be built there, red if not.
void drawGhost(Renderer2D& r, const Planet& p, const Planet::Room& room, bool ok, float time);

}  // namespace Rooms
