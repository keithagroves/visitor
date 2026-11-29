// Checks the galaxy (src/world/galaxy.cpp + galaxy_table.inc), and says how far
// each star drive gets from seed 1. Run by tools/galaxy_build.sh:
//
//   c++ -std=c++17 -O2 -Isrc/world tools/galaxy_check.cpp src/world/galaxy.cpp -o /tmp/galaxy_check
//   /tmp/galaxy_check [stranded.txt]
//
// It checks that every seed is exactly one star, inside the map, in the cell
// that lists it; then walks the galaxy from seed 1 at each drive's range
// (3, 6, 12 light years). What the galaxy is designed to give:
//   drive I   (3 ly)  the home galaxy, and neither companion
//   drive II  (6 ly)  the Cloud as well, not the Ember
//   drive III (12 ly) every star there is
// With a file name, the cells holding stars that even drive III cannot reach
// are written to it (galaxy_gen.py then leaves those cells empty).
// Exit: 0 all as designed, 2 only stranded stars left, 1 anything else.
#include "galaxy.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <queue>
#include <set>
#include <vector>

int main(int argc, char** argv) {
    const int N = Galaxy::cellsAcross();
    const float C = Galaxy::CELL;
    std::vector<float> X(Galaxy::SEEDS + 1), Y(Galaxy::SEEDS + 1);
    std::vector<unsigned char> seen(Galaxy::SEEDS + 1, 0);
    std::vector<std::vector<unsigned>> cell(N * N);
    long total = 0;
    int bad = 0;
    for (int cy = 0; cy < N; cy++) for (int cx = 0; cx < N; cx++) {
        int n = Galaxy::cellCount(cx, cy);
        for (int j = 0; j < n; j++) {
            float x, y, sx, sy;
            unsigned s = Galaxy::cellStar(cx, cy, j, x, y);
            Galaxy::starPos(s, sx, sy);
            bool ok = Galaxy::valid(s) && !seen[s] && sx == x && sy == y &&
                      x >= cx * C && x < cx * C + C && y >= cy * C && y < cy * C + C;
            if (!ok && bad++ < 5) printf("BAD star: cell %d,%d number %d seed %u\n", cx, cy, j, s);
            if (Galaxy::valid(s)) { seen[s] = 1; X[s] = x; Y[s] = y; cell[cy * N + cx].push_back(s); }
            total++;
        }
    }
    int missing = 0;
    for (unsigned s = 1; s <= Galaxy::SEEDS; s++) missing += !seen[s];
    float x1, y1, gx, gy;
    Galaxy::starPos(1, x1, y1);
    Galaxy::core(gx, gy);
    int near3 = 0;
    for (unsigned s = 2; s <= Galaxy::SEEDS; s++) near3 += std::hypot(X[s] - x1, Y[s] - y1) <= 3.0f;
    printf("%ld stars, %d bad, %d seeds without one. Seed 1 is at %.1f, %.1f: %.0f ly from the core, %d stars within 3 ly.\n",
           total, bad, missing, x1, y1, std::hypot(x1 - gx, y1 - gy), near3);
    bool fine = total == (long)Galaxy::SEEDS && !bad && !missing;

    // The companions (tools/galaxy_gen.py puts them here).
    auto inCloud = [&](unsigned s) { return std::hypot(X[s] - 1035.0f, Y[s] - 205.0f) < 120.0f; };
    auto inEmber = [&](unsigned s) { return std::hypot(X[s] - 165.0f, Y[s] - 175.0f) < 70.0f; };
    auto inDisc = [&](unsigned s) { return std::hypot(X[s] - gx, Y[s] - gy) < 420.0f; };
    unsigned centre = 1;
    float best = 1e9f;
    for (unsigned s = 1; s <= Galaxy::SEEDS; s++) {
        float d = std::hypot(X[s] - gx, Y[s] - gy);
        if (d < best) { best = d; centre = s; }
    }

    bool stranded = false;
    for (float range : {3.0f, 6.0f, 12.0f}) {
        std::vector<int> hops(Galaxy::SEEDS + 1, -1);
        std::queue<unsigned> q;
        q.push(1);
        hops[1] = 0;
        long got = 1;
        int far = 0, rc = (int)std::ceil(range / C);
        while (!q.empty()) {
            unsigned s = q.front();
            q.pop();
            int cx = (int)(X[s] / C), cy = (int)(Y[s] / C);
            for (int dy = -rc; dy <= rc; dy++) for (int dx = -rc; dx <= rc; dx++) {
                int ax = cx + dx, ay = cy + dy;
                if (ax < 0 || ay < 0 || ax >= N || ay >= N) continue;
                for (unsigned t : cell[ay * N + ax]) {
                    if (hops[t] >= 0) continue;
                    float ex = X[t] - X[s], ey = Y[t] - Y[s];
                    if (ex * ex + ey * ey <= range * range) { hops[t] = hops[s] + 1; far = std::max(far, hops[t]); q.push(t); got++; }
                }
            }
        }
        long disc = 0, discAll = 0, cloud = 0, cloudAll = 0, ember = 0, emberAll = 0;
        for (unsigned s = 1; s <= Galaxy::SEEDS; s++) {
            bool r = hops[s] >= 0;
            if (inCloud(s)) { cloudAll++; cloud += r; }
            else if (inEmber(s)) { emberAll++; ember += r; }
            else if (inDisc(s)) { discAll++; disc += r; }
        }
        printf("range %2.0f ly: %7ld of %u stars (%.2f%%), the farthest %d jumps off, the core %d; home disc %.2f%%, Cloud %.2f%%, Ember %.2f%%\n",
               range, got, Galaxy::SEEDS, 100.0 * got / Galaxy::SEEDS, far, hops[centre],
               100.0 * disc / discAll, 100.0 * cloud / cloudAll, 100.0 * ember / emberAll);
        double c = (double)cloud / cloudAll, e = (double)ember / emberAll, d = (double)disc / discAll;
        if (range == 3.0f && !(d > 0.99 && c < 0.01 && e < 0.01)) { printf("  NOT AS DESIGNED: drive I should reach the home disc and neither companion\n"); fine = false; }
        if (range == 6.0f && !(d > 0.999 && c > 0.99 && e < 0.01)) { printf("  NOT AS DESIGNED: drive II should reach the Cloud and not the Ember\n"); fine = false; }
        if (range == 12.0f) {
            if (!(c > 0.99 && e > 0.99)) { printf("  NOT AS DESIGNED: drive III should reach both companions\n"); fine = false; }
            if (got != (long)Galaxy::SEEDS) {
                stranded = true;
                std::set<int> cells;
                for (unsigned s = 1; s <= Galaxy::SEEDS; s++)
                    if (hops[s] < 0) cells.insert((int)(Y[s] / C) * N + (int)(X[s] / C));
                printf("  %ld stars in %zu cells cannot be reached at all\n", (long)Galaxy::SEEDS - got, cells.size());
                if (argc > 1) {
                    FILE* f = fopen(argv[1], "w");
                    for (int c2 : cells) fprintf(f, "%d\n", c2);
                    fclose(f);
                }
            }
        }
    }
    if (!fine) return 1;
    return stranded ? 2 : 0;
}
