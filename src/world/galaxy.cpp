#include "galaxy.h"
#include <cmath>

namespace Galaxy {

namespace {
constexpr long long CELLS = (long long)SIZE * SIZE;
constexpr long long CENTRE = (long long)(SIZE / 2) * SIZE + SIZE / 2;   // index of (500, 500)

unsigned int mix(unsigned int h) {
    h ^= h >> 16; h *= 0x7feb352du;
    h ^= h >> 15; h *= 0x846ca68bu;
    h ^= h >> 16;
    return h;
}
}  // namespace

bool seedToCell(unsigned int seed, int& x, int& y) {
    if (seed < 1 || seed > SEEDS) return false;
    long long k = seed - 1;
    // k = (index - CENTRE) mod CELLS (the doc's "+ 499,500"), so
    // index = (k + CENTRE) mod CELLS.
    long long index = (k + CENTRE) % CELLS;
    x = (int)(index % SIZE);
    y = (int)(index / SIZE);
    return true;
}

unsigned int cellToSeed(int x, int y) {
    if (x < 0 || y < 0 || x >= SIZE || y >= SIZE) return 0;
    long long index = (long long)y * SIZE + x;
    long long k = (index - CENTRE + CELLS) % CELLS;
    if (k >= (long long)SEEDS) return 0;
    return (unsigned int)(k + 1);
}

void starPos(unsigned int seed, float& x, float& y) {
    int cx = 0, cy = 0;
    if (!seedToCell(seed, cx, cy)) { x = y = -1.0f; return; }
    unsigned int h = mix(seed * 2246822519u + 0x165667b1u);
    float jx = ((h & 0xffffu) / 65535.0f) * 2.0f - 1.0f;
    float jy = ((h >> 16) / 65535.0f) * 2.0f - 1.0f;
    x = cx + 0.5f + jx * 0.32f;
    y = cy + 0.5f + jy * 0.32f;
}

float distance(unsigned int a, unsigned int b) {
    int t0, t1;
    if (!seedToCell(a, t0, t1) || !seedToCell(b, t0, t1)) return -1.0f;
    float ax, ay, bx, by;
    starPos(a, ax, ay);
    starPos(b, bx, by);
    return std::sqrt((ax - bx) * (ax - bx) + (ay - by) * (ay - by));
}

}  // namespace Galaxy
