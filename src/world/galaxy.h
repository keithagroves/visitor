#pragma once

#include <string>

// The galaxy (docs/universe.md): where each of the 999,998 star systems sits on
// the map. Nothing about a star is stored: its place comes from its seed and
// one table, galaxy_table.inc (made by tools/galaxy_gen.py), which says how
// many stars are in each CELL x CELL light-year cell of the map. The table is
// the shape of the galaxy: a barred spiral, its halo, two companion galaxies.
//
// Stars are numbered cell by cell (row by row), and a cell's stars are spread
// evenly inside it, each on its own patch of the cell with a jitter from its
// seed. Seed 1, where everyone starts, is the first star of a cell in one of
// the home galaxy's arms; the seeds count on from there and wrap round. Every
// seed is a star, and what is IN a system never depends on where it is: only
// the map and the drive's range use these positions, never the physics.
namespace Galaxy {

constexpr unsigned int SEEDS = 999998;   // seeds 1 .. SEEDS
constexpr float CELL = 4.0f;             // light years per cell of the table

int cellsAcross();                       // the table is cellsAcross() squared
float size();                            // the map's width and height, in light years
const unsigned char* counts();           // the table itself (for the map's picture of the galaxy)
void core(float& x, float& y);           // the home galaxy's centre

inline bool valid(unsigned int seed) { return seed >= 1 && seed <= SEEDS; }

// Where a star is on the map, in light years (-1, -1 for a seed that is not one).
void starPos(unsigned int seed, float& x, float& y);
// Distance between two stars, in light years (what the drive's range is
// measured in). -1 if either is not a star.
float distance(unsigned int a, unsigned int b);
// 0..1, from the seed alone: which stars the map shows first when there are
// too many on screen to show them all (the low numbers).
float rank(unsigned int seed);

// The stars of one cell: how many, and the j-th one.
int cellCount(int cx, int cy);
unsigned int cellStar(int cx, int cy, int j, float& x, float& y);
// The seeds of every star in a block of cells, as ranges "a-b,c-d,...": a row
// of cells is one run of seeds (two where the numbering wraps).
std::string seedRanges(int cx0, int cy0, int cx1, int cy1);

}  // namespace Galaxy
