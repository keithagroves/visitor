// A contact sheet of generated plant species, for tuning how they look
// (src/world/flora.cpp) without running the game.
//
//   c++ -std=c++17 -O1 tools/flora_sheet.cpp src/world/flora.cpp -o /tmp/flora_sheet
//   /tmp/flora_sheet <archetype 0..5> [first seed] [worlds] > sheet.svg
//
// One panel per world of that kind: its low plants three times each (small,
// middling, big), then its tree twice, beside a figure the astronaut's height.
#include "../src/world/flora.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

struct Svg : Flora::Canvas {
    std::string out;
    float tones[Flora::TONES][3];
    char fill[16] = "#000";
    float ox = 0, oy = 0, k = 1;          // plant units -> page
    void tone(Flora::Tone t) override {
        snprintf(fill, sizeof(fill), "#%02x%02x%02x", (int)(tones[t][0] * 255.0f + 0.5f),
                 (int)(tones[t][1] * 255.0f + 0.5f), (int)(tones[t][2] * 255.0f + 0.5f));
    }
    void poly(const float* xy, int n) override {
        out += "<polygon fill=\"";
        out += fill;
        out += "\" points=\"";
        char buf[48];
        for (int i = 0; i < n; i++) {
            snprintf(buf, sizeof(buf), "%.1f,%.1f ", ox + xy[2 * i] * k, oy - xy[2 * i + 1] * k);
            out += buf;
        }
        out += "\"/>\n";
    }
};

// The flora, crystal, ground and sky colours of each kind of world
// (system_gen.cpp: applyArchetype).
struct Look { float flora[3], mineral[3], ground[3], sky[3]; const char* name; };
const Look kLooks[6] = {
    {{0.40f, 0.55f, 0.32f}, {0.55f, 0.85f, 0.92f}, {0.56f, 0.53f, 0.49f}, {0.66f, 0.71f, 0.82f}, "Temperate"},
    {{0.62f, 0.58f, 0.30f}, {0.98f, 0.62f, 0.30f}, {0.72f, 0.48f, 0.29f}, {0.86f, 0.70f, 0.58f}, "Desert"},
    {{0.55f, 0.75f, 0.80f}, {0.78f, 0.93f, 1.00f}, {0.53f, 0.65f, 0.75f}, {0.80f, 0.88f, 0.94f}, "Ice"},
    {{0.40f, 0.30f, 0.28f}, {1.00f, 0.46f, 0.20f}, {0.29f, 0.24f, 0.23f}, {0.42f, 0.30f, 0.27f}, "Volcanic"},
    {{0.25f, 0.62f, 0.40f}, {0.85f, 0.95f, 0.50f}, {0.35f, 0.50f, 0.31f}, {0.60f, 0.78f, 0.76f}, "Jungle"},
    {{0.62f, 0.36f, 0.58f}, {0.55f, 0.96f, 0.62f}, {0.36f, 0.42f, 0.58f}, {0.86f, 0.80f, 0.67f}, "Exotic"},
};
const char* kFamily[] = {"stalk", "fern", "canopy", "spire", "cactus", "coral", "cap"};

std::string hex(const float c[3]) {
    char b[16];
    snprintf(b, sizeof(b), "#%02x%02x%02x", (int)(c[0] * 255), (int)(c[1] * 255), (int)(c[2] * 255));
    return b;
}

}  // namespace

int main(int argc, char** argv) {
    int arch = argc > 1 ? atoi(argv[1]) : 0;
    unsigned int seed0 = argc > 2 ? (unsigned int)atoi(argv[2]) : 1;
    int worlds = argc > 3 ? atoi(argv[3]) : 6;
    if (arch < 0 || arch > 5) arch = 0;
    const Look& L = kLooks[arch];
    const float K = 1.15f;                        // pixels per world unit
    const float PW = 760.0f, PH = 330.0f;         // a panel, world units
    const int cols = 2, rows = (worlds + cols - 1) / cols;
    Svg svg;
    svg.k = K;
    printf("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"%.0f\" height=\"%.0f\">\n", cols * PW * K, rows * PH * K);
    for (int w = 0; w < worlds; w++) {
        unsigned int seed = seed0 * 7919u + (unsigned int)w * 104729u + (unsigned int)arch * 31u;
        Flora::Kit kit = Flora::kit(seed, arch);
        float px0 = (w % cols) * PW * K, py0 = (w / cols) * PH * K, ground = py0 + (PH - 46.0f) * K;
        printf("<rect x=\"%.0f\" y=\"%.0f\" width=\"%.0f\" height=\"%.0f\" fill=\"%s\"/>\n", px0, py0, PW * K, PH * K,
               hex(L.sky).c_str());
        printf("<rect x=\"%.0f\" y=\"%.0f\" width=\"%.0f\" height=\"%.0f\" fill=\"%s\"/>\n", px0, ground, PW * K,
               46.0f * K, hex(L.ground).c_str());
        // The astronaut, for scale: 36.5 units.
        printf("<rect x=\"%.0f\" y=\"%.0f\" width=\"%.0f\" height=\"%.0f\" rx=\"6\" fill=\"#f4f6fa\"/>\n", px0 + 14.0f * K,
               ground - 36.5f * K, 13.0f * K, 36.5f * K);
        std::string label = std::string(L.name) + " " + std::to_string(w) + ":";
        float x = 62.0f;
        for (int i = 0; i < kit.count; i++) {
            const Flora::Species& s = kit.species[i];
            Flora::tones(s, L.flora, L.mineral, svg.tones);
            int n = s.tall ? 2 : 3;
            for (int j = 0; j < n; j++) {
                float t = n > 1 ? (float)j / (float)(n - 1) : 0.5f;
                float size = s.sizeMin + (s.sizeMax - s.sizeMin) * t;
                float half = size * s.halfWidth();
                x += half + (s.tall ? 14.0f : 8.0f);
                svg.ox = px0 + x * K;
                svg.oy = ground;
                svg.out.clear();
                Flora::draw(s, size, 0.731f + (float)(i * 7 + j) * 1.913f, 2.0f, 1.0f / K, svg);
                fputs(svg.out.c_str(), stdout);
                x += half;
            }
            x += 18.0f;
            char buf[96];
            snprintf(buf, sizeof(buf), " %s%s(L%d a%d leaf%d tip%d)", s.tall ? "TALL " : "", kFamily[s.family], s.levels,
                     s.arms, (int)s.leaf, (int)s.tip);
            label += buf;
        }
        printf("<text x=\"%.0f\" y=\"%.0f\" font-family=\"Menlo,monospace\" font-size=\"13\" fill=\"#10141c\">%s  woods %.2f trees %.2f</text>\n",
               px0 + 10.0f, py0 + 18.0f, label.c_str(), kit.woods, kit.trees);
    }
    printf("</svg>\n");
    return 0;
}
