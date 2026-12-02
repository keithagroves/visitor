#pragma once

// Everything you can carry, one row each. An item's id is its place in
// App::pack and App::hold and in the page's catalog (shell.html: ITEMS), so
// ids are never reused or reordered: a new thing is a new row at the end.
//
// Two kinds.
//   MATERIALS are what you gather. They take room in the pack and the hold,
//   go in the hold when you board, are what traders pay for (Trade prices
//   ids 0 .. MATERIALS - 1) and are what a crash or a blackout costs you.
//   KIT is what you use. It is on the item bar (main.cpp: the item bar), takes
//   no room, has its own limit, stays on you and is not lost with the pack.
namespace Items {

constexpr int MATERIALS = 12;    // ids 0..11: carbon, ferrite, the seven crystals, calcite, glowcap, gold
constexpr int FLARE = 12;
constexpr int ROOM = 13;         // a module (the code says room), packed flat: put up from the item bar (main.cpp: Rooms)
constexpr int COUNT = 14;

struct Def {
    const char* name;    // as a notice says it
    bool kit;            // kit, not a material (see above)
    int carry;           // kit: the most you carry at once
    bool stays;          // stays on you when you board (carbon is your air)
};

inline const Def& def(int id) {
    static const Def table[COUNT] = {
        {"carbon", false, 0, true},
        {"ferrite", false, 0, false},
        {"lumenite", false, 0, false},
        {"sunstone", false, 0, false},
        {"cryolite", false, 0, false},
        {"emberglass", false, 0, false},
        {"verdite", false, 0, false},
        {"xenolith", false, 0, false},
        {"moonshard", false, 0, false},
        {"calcite", false, 0, false},
        {"glowcap", false, 0, false},
        {"gold", false, 0, false},
        {"flares", true, 12, true},
        {"modules", true, 3, true},
    };
    return table[id >= 0 && id < COUNT ? id : 0];
}
inline bool isKit(int id) { return id >= 0 && id < COUNT && def(id).kit; }

}  // namespace Items
