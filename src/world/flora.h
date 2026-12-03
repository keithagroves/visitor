#pragma once

// What grows on a world: its own plant species.
//
// Every world with plants has a few species of its own, grown from the
// world's seed: the same on that world for everyone who lands there, and on
// no other. A species is a recipe — a family (how the plant is built) and a
// handful of numbers (how many times it branches, at what angle, how much
// each branch shortens, what its tips carry). Flora::draw grows a plant from
// its recipe, branch by branch, as flat shapes in a few tones.
//
// The numbers are not free. Each family keeps to ranges that are known to
// look like a plant, and the kind of world steers them: a jungle's trees
// droop and are leafy, a desert grows thick stems with few branches, an ice
// world sparse spires. Random recipes with no such limits look like
// scribbles.
//
// Nothing here knows about the renderer: a plant is drawn through a Canvas
// (NearField has one over Renderer2D; tools/flora_sheet.cpp has one that
// writes a contact sheet of species as an SVG, for tuning the look).
namespace Flora {

// How a plant is built.
enum Family : unsigned char {
    Stalk,      // a stem with leaves up it and something at the top: a flower, a bulb
    Fern,       // fronds arching out from one point: a fern, a rosette; on a trunk, a palm
    Canopy,     // a trunk that forks and forks again, with leaves at the ends: a tree, a bush
    Spire,      // one straight leader with tiers round it: a fir, a stack of beads
    Cactus,     // thick stems: a column with arms, a barrel, a chain of pads
    Coral,      // bare forking limbs: coral, a thorn bush, a dead tree
    Cap,        // a stem and a cap: mushrooms, alone or in a cluster
    FAMILIES
};

// What the leaves (or the family's equivalent) look like.
enum Leaf : unsigned char {
    Blade,      // long and pointed
    Oval,       // a pointed oval
    Round,      // a disc
    // Canopy: the leaf mass at each branch end
    Puff,       // a round clump
    Flat,       // a wide flat clump (an umbrella crown)
    Fan,        // a spray of blades
    Drip,       // a clump with strands hanging from it
    Bare,       // none
    // Spire: its tiers
    Skirt,      // a toothed skirt
    Beads,      // a bead
    // Cactus: its body
    Column, Paddle, Barrel,
    // Cap: its cap
    Dome, Disc, Cone, Bell,
};

// What the tips carry.
enum Tip : unsigned char { NoTip, Bulb, Flower, Spike, Knob, Polyp };

struct Species {
    Family family = Stalk;
    Leaf leaf = Oval;
    Tip tip = Bulb;
    bool tall = false;          // tree-sized: it grows in stands and woods
    float sizeMin = 20.0f, sizeMax = 37.0f;     // height, world units
    int levels = 1;             // how many times it branches (or: rows of leaflets, stacked caps)
    int arms = 2;               // branches at a fork (or: leaves, fronds, tiers, stems)
    float spread = 30.0f;       // degrees between the branches at a fork (or: a fan's half-angle)
    float shrink = 0.72f;       // a branch's length over its parent's
    float girth = 0.075f;       // the stem's width over the plant's height
    float droop = 0.0f;         // degrees a branch turns toward the ground along its length (< 0: upswept)
    float curl = 0.0f;          // degrees every branch turns the same way: spirals
    float lean = 6.0f;          // degrees individuals lean, either way
    float crown = 0.3f;         // the leaf mass (or leaves, tiers, cap) against the plant's height
    float bare = 0.35f;         // share of the height that is bare stem
    float accent = 0.0f;        // how much of the world's crystal colour it shows, 0..1
    float sway = 3.0f;          // degrees its tips move in the air
    // Its green against the world's flora colour: a turn of hue (degrees), a
    // value, and how dark its wood is against its leaves.
    float hue = 0.0f, value = 1.0f, wood = 0.45f;
    unsigned int id = 0;        // (so two species of one family differ in the small things too)

    // Harvest: carbon from one of this size, and beam-seconds to cut it.
    int carbon(float size) const;
    float toughness(float size) const;
    // Half its width over its height (for what is on screen, and for the
    // cursor).
    float halfWidth() const;
};

// A world's species: the low ones first, then the tall one if it has one.
struct Kit {
    Species species[3];
    int count = 0;
    int low = 0;                // how many of them are low plants (species[0 .. low - 1])
    int tall = -1;              // the tall one's index (-1 = no trees here)
    float trees = 0.0f;         // stands of the tall species per 1000 units of open ground
    float woods = 0.0f;         // share of the ground plants like that is wooded
};
// (archetype: Planet::archetype.)
Kit kit(unsigned int seed, int archetype);

// The tones a plant is drawn in: its wood, its leaves, and the world's
// crystal colour for flowers and fruit, each as a shaded and a lit face.
enum Tone : unsigned char { Wood, WoodLit, LeafShade, LeafLit, Accent, AccentLit, TONES };
// Those tones for a species, from the world's flora and mineral colours.
void tones(const Species& s, const float flora[3], const float mineral[3], float out[TONES][3]);

// Where a plant is drawn. Coordinates are the plant's own: the origin at its
// foot, x along the ground, y up.
struct Canvas {
    virtual ~Canvas() = default;
    virtual void tone(Tone t) = 0;
    // A convex polygon: n points as x, y pairs (n <= 24).
    virtual void poly(const float* xy, int n) = 0;
};

// Which of a plant to draw: all of it, or — for a tree that stands in front of
// whoever walks past — its bare stem and everything else as two halves, so
// the walker can go behind the trunk and still never be hidden by the leaves.
enum Part : unsigned char { Whole, Stem, Crown };

// Grow one plant of a species. `size` is its height, `phase` what makes it
// this plant and not its neighbour, `clock` where its movement in the air
// has got to (radians: NearField::Frame::sway, which runs on faster in a
// gust and wraps at SWAY_WRAP), and `px` the size of a pixel in the plant's
// units (detail too small to see is left out). `wind` is how hard it blows
// across the plant, -1 .. 1 (+ = toward +x): it leans that way and moves
// more.
constexpr float SWAY_WRAP = 16.0f * 3.14159265358979f;   // (a whole number of turns at every pace: see draw)
void draw(const Species& s, float size, float phase, float clock, float px, Canvas& out, Part part = Whole,
          float wind = 0.0f);

}  // namespace Flora
