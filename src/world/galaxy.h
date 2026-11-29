#pragma once

// The galaxy (docs/universe.md): a GALAXY_SIZE x GALAXY_SIZE grid of cells,
// one star system per cell, and the system's seed IS its cell. Nothing about
// the galaxy is stored: a star's cell, its spot inside the cell and what the
// map says about it (previewSystem) all come from the seed.
//
//   index = y * 1000 + x                       (0 .. 999,999)
//   k     = (index + 499,500) mod 1,000,000    (the offset puts k = 0 at the centre)
//   seed  = 1 + k, or no star if k >= 999,998  (the two cells left over are empty)
//
// So seed 1, where everyone starts, is the centre cell (500, 500), and every
// seed the game has ever used is still there with the same contents. Galaxy
// coordinates are only for the map and the drive's range; they never reach
// the physics, which works inside one system at a time.
namespace Galaxy {

constexpr int SIZE = 1000;
constexpr unsigned int SEEDS = 999998;   // seeds 1 .. SEEDS

// The cell a seed is in (false for a seed outside 1..SEEDS).
bool seedToCell(unsigned int seed, int& x, int& y);
// The seed of the star in a cell; 0 = no star there (off the map, or one of
// the two empty cells).
unsigned int cellToSeed(int x, int y);

// Where the star sits on the map, in cells: its cell plus a jitter from the
// seed (up to 0.32 of a cell each way), so the map does not look like a grid.
void starPos(unsigned int seed, float& x, float& y);
// Distance between two stars on the map, in cells (what the drive's range is
// measured in). -1 if either is not a star.
float distance(unsigned int a, unsigned int b);

}  // namespace Galaxy
