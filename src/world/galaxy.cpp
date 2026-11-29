#include "galaxy.h"
#include <algorithm>
#include <cmath>
#include <vector>

namespace Galaxy {

namespace {
#include "galaxy_table.inc"

unsigned int mix(unsigned int h) {
    h ^= h >> 16; h *= 0x7feb352du;
    h ^= h >> 15; h *= 0x846ca68bu;
    h ^= h >> 16;
    return h;
}

// prefix[c] = how many stars are in the cells before cell c (row by row).
const std::vector<unsigned int>& prefix() {
    static std::vector<unsigned int> p;
    if (p.empty()) {
        p.resize(TABLE_N * TABLE_N + 1);
        unsigned int sum = 0;
        for (int i = 0; i < TABLE_N * TABLE_N; i++) { p[i] = sum; sum += kCounts[i]; }
        p[TABLE_N * TABLE_N] = sum;      // == SEEDS (galaxy_gen.py makes sure)
    }
    return p;
}

// Stars are numbered k = 0 .. SEEDS-1 cell by cell; seed 1 is number START_K.
unsigned int seedOf(unsigned int k) { return (k + SEEDS - START_K) % SEEDS + 1; }
unsigned int numberOf(unsigned int seed) { return (seed - 1 + START_K) % SEEDS; }

// The j-th of a cell's n stars: the cell is cut into k x k patches (the
// smallest square that holds n), the stars are dealt evenly over the patches,
// and each sits somewhere inside its own. So a cell's stars keep apart
// whatever their number, and the map has no clumps or holes of its own.
// (All of it comes from the cell and j, not the seed: changing how many stars
// one cell has moves no star in any other.)
void place(int cell, int n, int j, float& x, float& y) {
    int k = 1;
    while (k * k < n) k++;
    int K = k * k;
    int first = (int)(mix((unsigned int)cell * 2654435761u + 0x51ed270bu) % (unsigned int)K);
    int slot = (first + (int)((long long)j * K / n)) % K;
    unsigned int h = mix(((unsigned int)cell * 2246822519u) ^ ((unsigned int)j * 3266489917u + 0x165667b1u));
    float jx = (h & 0xffffu) / 65536.0f, jy = (h >> 16) / 65536.0f;
    float patch = CELL / k;
    // (Kept off the patch's edges, so two neighbours are never on top of each other.)
    x = (cell % TABLE_N) * CELL + (slot % k + 0.15f + 0.70f * jx) * patch;
    y = (cell / TABLE_N) * CELL + (slot / k + 0.15f + 0.70f * jy) * patch;
}
}  // namespace

int cellsAcross() { return TABLE_N; }
float size() { return TABLE_N * CELL; }
const unsigned char* counts() { return kCounts; }
void core(float& x, float& y) { x = CORE_X; y = CORE_Y; }

void starPos(unsigned int seed, float& x, float& y) {
    if (!valid(seed)) { x = y = -1.0f; return; }
    const std::vector<unsigned int>& p = prefix();
    unsigned int k = numberOf(seed);
    // The last cell whose first star is number <= k.
    int cell = (int)(std::upper_bound(p.begin(), p.end() - 1, k) - p.begin()) - 1;
    place(cell, kCounts[cell], (int)(k - p[cell]), x, y);
}

float distance(unsigned int a, unsigned int b) {
    if (!valid(a) || !valid(b)) return -1.0f;
    float ax, ay, bx, by;
    starPos(a, ax, ay);
    starPos(b, bx, by);
    return std::sqrt((ax - bx) * (ax - bx) + (ay - by) * (ay - by));
}

float rank(unsigned int seed) { return mix(seed * 3266489917u + 0x2545f491u) / 4294967296.0f; }

int cellCount(int cx, int cy) {
    if (cx < 0 || cy < 0 || cx >= TABLE_N || cy >= TABLE_N) return 0;
    return kCounts[cy * TABLE_N + cx];
}

unsigned int cellStar(int cx, int cy, int j, float& x, float& y) {
    int cell = cy * TABLE_N + cx;
    place(cell, kCounts[cell], j, x, y);
    return seedOf(prefix()[cell] + (unsigned int)j);
}

std::string seedRanges(int cx0, int cy0, int cx1, int cy1) {
    const std::vector<unsigned int>& p = prefix();
    cx0 = std::max(cx0, 0); cy0 = std::max(cy0, 0);
    cx1 = std::min(cx1, TABLE_N - 1); cy1 = std::min(cy1, TABLE_N - 1);
    std::string out;
    auto add = [&](unsigned int a, unsigned int b) {     // seeds a..b, in order
        if (!out.empty()) out += ",";
        out += std::to_string(a) + "-" + std::to_string(b);
    };
    for (int cy = cy0; cy <= cy1; cy++) {
        unsigned int k0 = p[cy * TABLE_N + cx0], k1 = p[cy * TABLE_N + cx1 + 1];   // numbers k0 .. k1-1
        if (k1 <= k0) continue;
        unsigned int a = seedOf(k0), b = seedOf(k1 - 1);
        if (a <= b) add(a, b);
        else { add(a, SEEDS); add(1, b); }               // the numbering wraps inside this row
    }
    return out;
}

}  // namespace Galaxy
