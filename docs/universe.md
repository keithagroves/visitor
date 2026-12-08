# Plan: a big universe

Status: **built** 2026-11-28, stages 1 to 5 (stage 6 in part: the map
counts what you have visited, charted and named). The plan was written
2026-11-27. Each **Decide** below was settled on its suggested default; *As
built* notes say where the build differs from the plan or adds to it.

**Reshaped later on 2026-11-28:** the first build laid the stars out as the
plan's square grid, and the map looked like an even field of dots. They are
now laid out as a galaxy: see *The galaxy, as it is now*, which replaces
what *The galaxy* and Stage 1's mapping say below. Everything else stands.

## Goal

A universe large enough that no one runs out of places to go, and a reason to
go there: worlds you are the first to see, and get to name.

The size stays as it is: **999,998 systems** (seeds 1–999,998, the range
`finishJump` already uses). What changes is how they are laid out and reached.
Today the star drive is a chain: each system has exactly one "next" system
(a hash of its seed). This plan replaces the chain with a **galaxy map**: every
system has a place on a map, and you jump to the one you pick, within the
drive's range.

## Why performance does not change

- **One system is loaded at a time**, as now. Its planets, terrain, caves and
  digs exist only while you are in it. A jump still saves and reloads the page
  into the new seed.
- **Nothing about the galaxy is stored.** A system's place on the map, and
  what the map says about it, come from its seed. The map draws only the cells
  on screen, and each one costs a few random numbers (see Stage 1). It does
  not run the system generator.
- **Galaxy coordinates never touch the physics.** They are whole-number cells
  on the map. Inside a system the float coordinates stay as they are (the
  ~2.1M-unit limit noted in [system_gen.cpp](../src/world/system_gen.cpp) is
  per system and unaffected).
- **The shaders' 10-body cap** (`SHADER_MAX_PLANETS`) is per system and
  unaffected.
- **What grows is the save and the server's records**, by what players change
  and name. Both are bounded (Stages 3 and 5).

## The galaxy, as it is now

The 999,998 systems are a barred spiral galaxy and two small companions on a
map 1,200 light years across. Every seed is still a star with the same
contents; only where it sits changed.

- **The shape is one table**, [galaxy_table.inc](../src/world/galaxy_table.inc):
  how many stars are in each 4 × 4 light-year cell (300 × 300 cells, a byte
  each). [galaxy.cpp](../src/world/galaxy.cpp) numbers the stars cell by cell
  and spreads each cell's stars evenly inside it, so a seed's place is a
  lookup and nothing about the galaxy is stored or computed at run time
  beyond that.
- **The table is designed, then baked.** [tools/galaxy_gen.py](../tools/galaxy_gen.py)
  draws the density from parts (disc, bar, two main arms and two faint ones,
  dust lanes, clusters along the arms, a thin halo with globular clusters,
  the companions and the streams of stars that join them) and turns it into
  whole numbers of stars. `tools/galaxy_build.sh` runs it, then
  [galaxy_check.cpp](../tools/galaxy_check.cpp): every seed exactly one
  star, and how far each drive gets. The table is committed, so every player
  and every later build has the same map. **A new table moves every star for
  everyone** (systems and names go by seed and are untouched, but what is in
  reach of what changes).
- **Seed 1 is in one of the home galaxy's arms**, 292 light years from the
  core, with 35 stars within 3. (My call: the core is somewhere to travel to,
  104 jumps with the first drive.)
- **What each drive reaches**, by design and checked by the tool:

  | Drive | Range | Reaches |
  |---|---|---|
  | I | 3 ly | the home galaxy's disc (94% of all stars), neither companion |
  | II | 6 ly | the nearer companion ("the Cloud") across a thin stream, the gaps in the disc's rim |
  | III | 12 ly | every star: the far companion ("the Ember"), the halo and its globular clusters |

  The companions' names are only in the tools and docs so far; the map does
  not label them.
- **The map goes from the whole galaxy to single stars.** Its light is a
  picture made from the same table (one smooth ramp of colour, soft: deep
  blue where stars are thin, pale in the arms, warm at the core), so it is
  always a true picture of where the stars are. Over it are the stars
  themselves: all of them when few enough are in view, otherwise the ones the
  game shows first (a fixed order by seed), so more come out as you close in.
  The first time the map opens (and after every jump) it starts on the whole
  galaxy and dives to where you are. G goes out to the whole galaxy and back;
  a click from far out goes in to that spot; a corner map shows where you
  are looking. Close in it is the map as before: pick a star, see its card,
  jump.
- **The Atlas is asked for names by runs of seeds** (`GET /atlas?ranges=a-b,c-d`:
  the game says which seeds are in view, `galaxyRanges`), not by grid cells.
  `?cells=` still answers, for pages loaded before the change.

## The galaxy (the first layout, replaced)

A 1000 × 1000 grid of cells, one system per cell (two cells left over). The
seed is the cell:

```
index = y * 1000 + x                       (0 .. 999,999)
k     = (index + 499,500) mod 1,000,000    (the offset puts k = 0 at the centre)
seed  = 1 + k, or no star if k >= 999,998  (the two cells left over are empty)
```

- **Seed 1, where everyone starts, is the centre cell (500, 500).** Every
  existing seed still exists and keeps its contents, so saves keep working:
  only the map position is new.
- A star's spot inside its cell is jittered from the seed, so the map does not
  look like a grid.
- **Decide: the galaxy's shape.** Default: every cell has a star (a square
  field). Alternative: a density map (a disc, or spiral arms) where some cells
  are empty. That looks better, but leaves fewer than a million systems and
  makes some routes impossible at low range. **Taken: the square field.**
- *As built:* [src/world/galaxy.cpp](../src/world/galaxy.cpp). The jitter is up
  to 0.32 of a cell each way, and the drive's range is measured between the
  jittered spots, so what the map shows lit is exactly what the drive reaches.
  The two empty cells are (498, 500) and (499, 500), just left of seed 1.

## Stages

Each stage leaves the game playable.

### Stage 1 — Seed ↔ cell, and a system preview

- **Mapping:** `seedToCell` / `cellToSeed` (the formula above), with a test
  that runs both ways for every seed.
- **Preview:** `previewSystem(seed)` runs only the start of `generateSystem`'s
  random number sequence: the star's name, then the planet count, then whether
  there is an inner world. Those are its first draws, so the preview is cheap
  and always agrees with the real system.
- The preview is what the map shows: star name and colour, and how many
  worlds.
- *As built:* the colour is drawn after the orbits, so the preview runs the
  whole lineup (every random draw before the first body is built:
  `planLineup` in system_gen.cpp), and `generateSystem` runs the same
  function. It is still only random numbers, about half a microsecond a star.
  It also gives each planet's kind, which the map shows as coloured dots.
  Tests (native, not in the repo): seed ↔ cell both ways for every seed; 600
  systems byte-identical before and after the refactor; preview against the
  built system for 300 seeds.

### Stage 2 — The galaxy map, and jumping where you choose

- **Opening the map:** with a star drive, clear of every world, J (or a Jump
  button on touch) opens the galaxy map, centred on where you are, instead of
  jumping straight away.
- **On the map:** stars in range are lit; the others are dim. Tapping a star
  shows its preview and Jump. Systems you have been to, and named worlds
  (Stage 5), get marks.
- **The jump itself is unchanged:** the spool-up, the white-out and the reload,
  into the seed you picked.
- **Arriving (2026-12-08):** the ship comes out in orbit round the new
  system's home world, over a trading post, with the autopilot holding the
  orbit (`arriveInOrbit`): you take it down yourself. The user, after a jump
  had dropped them in and then played the new game's crash: "Maybe it should
  take us into orbit of a planet instead." (The crash was a leftover: the
  page readies a new game behind the title, which starts falling, and the
  run a jump starts never stopped that fall.) My calls, unconfirmed: the home
  world, the orbit the autopilot keeps, and the place above the post.
- **Range:** **Decide.** Default: the drive reaches 3 cells, and further drive
  upgrades reach 6, then 12. This makes range part of the equipment ladder in
  [gameplay.md](gameplay.md). **Taken.** Star drive II is 5,000 credits, 15 of
  every crystal kind in the system and 40 gold; III is 9,000, 20 of every
  kind and 60 gold (my numbers).
- **Does the drive still burn out each jump?** **Decide.** Default: no. The
  drive is kept, and each jump costs fuel plus a crystal instead. With a map
  you can go back, and rebuilding the drive every jump would make that
  tiresome. **Taken.** A jump burns 40 fuel and one crystal (of the kind you
  have most of, from the hold first). You arrive with what is left in the
  tank, but never less than 20 (the stock drop-in), so the first landing in
  a new system is always possible (my numbers and rule).
- *As built:* J opens the map anywhere (not only with a drive), so you can
  look before you can go; the card under a star says why Jump is not
  available (no drive, out of range, take off, fly clear, fuel, no crystal).
  The map: drag or arrows to pan, wheel, pinch or +/- to zoom, H back here,
  J or Esc to close; on touch, a Galaxy button. Stars you have been to have
  a teal ring; systems with names a gold mark, and named stars a gold label.
- **Online:** nothing changes. Players are already grouped by system on the
  server (one room per seed), so whoever picks the same star meets there.

### Stage 3 — The save remembers systems you have left

Today the save holds one system's state (which worlds are charted and visited,
each post's stock), and a jump starts the next one fresh. Going back would
show everything uncharted again.

- **New block in the save:** a block keyed by seed for every system you have
  been to. It holds the charted and visited bits and the posts' stock, and
  later your names (Stage 4). A version bump, so old saves load with an empty
  block.
- **Cap:** the most recent 300 systems, which fits easily in localStorage.
  Older ones forget the posts' stock but keep the charted bits, which cost
  only a few bytes each.
- The map reads this block to mark where you have been.
- *As built:* the block is its own localStorage key, `visitor:systems` (a JSON
  object by seed), beside `visitor:save`, so the save (then a flat array of
  numbers, named fields since 2026-12-05) needed no version bump. The game writes the system you are in
  to it on every save and on the jump (`rememberSystem`), and reads it back
  on arrival (`recallSystem`). A save made just after a jump now also keeps
  the flares and the tank.

### Stage 4 — Naming worlds (on your own)

- **Who can name:** when you chart a world no one has named (the existing
  "Discovered …" moment), the banner offers **Name it**.
- **The name box:** 3–20 characters; letters, digits, spaces, `'` and `-`.
- **Where names show:** in your HUD, the system map (M), nav labels and the
  galaxy map. The generated name stays underneath ("Halcyon · Selum IV").
- **Offline:** names live in your save (Stage 3's block).
- **Decide: what can be named.** Default: planets and moons now, and the star
  (the system's name) once you have charted every world in it. That gives a
  reason to finish a system before moving on. **Taken.**
- *As built:* N names, at any time: the world just charted (for 20 s after
  the banner), else the world you are at, else the star, whichever has no
  name yet; failing that, it renames your own. The banner has a Name it
  button (for touch). The HUD's Type row becomes "Selum · Temperate world"
  under the new name.

### Stage 5 — Shared names (online)

So that a name is seen by everyone, and the first to arrive gets the credit.

- **Where names are kept:** a new Durable Object on the worker, **Atlas**,
  like the existing global Chat room. It is one store for every name in the
  galaxy, keyed by (seed, body), holding the name, who named it and when.
  - **First name wins.** Only the namer can rename, and only within a day.
  - The Atlas checks length and characters again, and runs a short blocklist.
- **How the map gets them:** `GET /atlas?cells=x0,y0,x1,y1` returns the names
  in a region, and the galaxy map asks for what is on screen.
- **How you see a new name:** entering a system fetches its names. The chat
  feed announces new names: *"Keith named Selum IV 'Halcyon'"*. That feed is
  the advertisement for exploring.
- **Cost:** one row written per name. The free tier's 100,000 writes a day is
  far above what naming needs.
- **Decide: moderation beyond the blocklist.** Default: a debug-only Clear
  button for names, and nothing more until it is needed. **Taken.** The
  button (debug panel, "Clear a name…") needs the worker's `ATLAS_ADMIN`
  secret (`npx wrangler secret put ATLAS_ADMIN`); without the secret, nothing
  can be cleared.
- *As built:* the rules (length, characters, blocklist, seed → cell) are one
  file shared by both servers, [worker/src/atlas_rules.js](../worker/src/atlas_rules.js);
  server/server.mjs keeps an Atlas in memory for local tests. Who you are is
  two random ids in localStorage: a secret key (the Atlas keeps only its
  hash) that proves a name is yours, and a public id that marks your names
  as yours on other screens. The page posts as text/plain so there is no
  CORS preflight. A name given offline is marked pending and goes to the
  Atlas the next time you are online in that system, unless someone named
  it first (theirs wins, and you are told). The map fetches names by
  32-cell block, kept two minutes.

### Stage 6 — Exploration credit (later)

- The galaxy map shows who discovered each system, and your own count:
  systems visited, worlds charted, worlds named.
- Possibly a small credit reward for each world you name, paid once.

## What this does not change

- How a system is generated, and its float coordinates. The cap of 4–6
  planets plus moons stays.
- Every system's home world is still Temperate. That is fine for now: it means
  every jump lands somewhere breathable. Making home worlds vary is a separate
  decision.
- One system in memory; a page reload between systems.

## Files it touches

- [src/world/system_gen.cpp](../src/world/system_gen.cpp): the preview, and the
  seed ↔ cell mapping (or a new `galaxy.cpp` beside it).
- [src/core/main.cpp](../src/core/main.cpp): `tryJump` / `finishJump` take a
  chosen seed; the save's systems block; the naming moment.
- [shell.html](../shell.html): the galaxy map view, the name box, and showing
  names.
- [worker/src/index.js](../worker/src/index.js): the Atlas Durable Object and
  its `/atlas` route; plus a binding and migration in `wrangler.jsonc`.
- Docs: [gameplay.md](gameplay.md) (range on the equipment ladder, naming),
  [overview.md](overview.md).
