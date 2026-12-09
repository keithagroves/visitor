---
name: gameplay
description: The game design — what the player is trying to do, the loop, the decisions that turn the sandbox into a game (goal, gates, health and air, pack and hold, what failing costs, saving), the equipment ladder and what every resource is for, and the order to build it in. The reference every gameplay feature is checked against.
tags: [design, gameplay, progression, economy, reference]
---

# Gameplay — Visitor

Status: decided 2026-11-22; **all eight build steps built 2026-11-23**
(see *Build order* for what each step became and *Tuning* for what has not
been played through yet). If a decision turns out wrong in play, change it
here first, then in the code. Numbers are first passes to be tuned by
playing. The **decisions** are the part that should not drift.

## Where we are

Everything in the game today is a good toy and none of it is a game yet. You
can fly, land, walk, mine, dig, find caves and ore, and trade with the locals
— but nothing asks you to, nothing stops you, and nothing is at stake except
a crash that wipes the lot. The upgrades for sale make things 30% faster and
do not let you do anything you could not already do. There is no reason to
visit a second world.

A game needs four things this is missing: a **goal**, **walls** that
equipment gets you past, **limits** that make a trip a decision, and
**failure** you can recover from.

## The game in one paragraph

You are the Visitor: one small ship, a suit and a hand tool, dropped into a
star system that is not yours. The ship cannot leave it. The **star drive**
that can is built from a piece of every kind of world here. So you work
outward — the home world's surface, then under it, its moon, the near
planets, the hostile ones — and each place gives you the material for the
equipment that makes the next place possible. Build the drive, jump to the
next star, and do it again somewhere stranger.

## The loop

1. **Land** somewhere worth it. (Landing is the skill. It stays hard.)
2. **Go out on foot** for as long as the suit lasts and as far as you dare
   from the ship.
3. **Take what your tool can take**, until the pack is full.
4. **Get it back**: to the ship's hold, then to a trading post.
5. **Sell** the surplus for credits; **keep** the key materials.
6. **Upgrade**: the trader builds equipment from materials plus credits.
7. The upgrade **opens a place you could not work before**. Go there.

Every decision below exists to make one of those seven steps a choice.

## The decisions

**1. The goal is to leave.** Build the star drive, jump to the next system.
That is the win, and it is also how the "whole universe" arrives: a system is
a chapter, the jump is the chapter break, and equipment carries over.
*Not:* a score to chase, a quota of cows, an endless sandbox with no end.
(Since 2026-11-28 the next system is yours to pick: the galaxy map, J, shows
every star the drive reaches, and the worlds you are first to chart are
yours to name. See [universe.md](universe.md).)

The drive is the only way out: no amount of flying reaches another star,
and the game says so rather than let the ship drift until the tank is dry.
A quarter again as far from the star as the farthest world, an *Open space*
banner says there is nothing out there for light years (with a drive: that
J picks a star to jump to), each time the ship goes out; without a drive
the objective line says to turn back until it has come in again.
(updateBeyond in main.cpp.)

**2. Progress is equipment, and equipment is never lost.** Not in a crash,
not when the suit fails, not on a jump. What you have built is the save file
that matters. *Not:* the current restart-from-nothing on a crash.

**3. Traders build upgrades from materials plus credits. There is no crafting
menu.** One panel does selling, buying and building (three tabs: *Sell*,
*Buy*, and *Upgrades* — a tile per upgrade under ship / suit / tool; Sell
and Buy were one tab until 2026-12-05, the user: "Buy and sell should be on
different tabs to keep it cleaner"; the third was called *Equipment* until
2026-12-08). The panel does not open on the tabs: after the first visit's
welcome, a trader first just says hello, Animal Crossing style, with what
you can ask: *I have things to sell*, *What do you have for sale?*, *Can you
build me an upgrade?* (*Can you mend my ship?* while it is broken) and
*Never mind*. A choice opens the whole panel on its tab; the one that moves
you on (selling first, then the mending, or an upgrade you can build, with
how many are ready) is marked. The user, 2026-12-08: "maybe we should have
animal crossing style options. So initially you don't see the overwhelming
menu screen. It just an alien chat saying. Hey visitor, let me know if I can
help you. Sell, Buy, Upgrade or something. Maybe those three categories
could be refined better." My calls, unconfirmed: the wording of the choices,
the marked one, and *Upgrades* for the tab. Every tier's key
material comes from the next place out, so credits alone never buy past the
first tier: you cannot farm grass at home and buy your way to the end.
*Not:* a crafting grid, recipes with intermediate parts, a workbench.

**4. Three pieces of equipment, three walls.** Each answers one question, and
that is the only thing it gates:

| Equipment | The question | The wall |
|---|---|---|
| **Ship** | Where can you go? | **Range** — the tank decides which worlds one hop reaches |
| **Suit** | How long can you stay, how much can you carry? | **Time** — the air bar on hostile worlds; the pack's size |
| **Tool** | What can you take? | **Hardness** — a beam that digs longer (Drill beam) opens the underground; gold needs one that collects better (Collector) |

**5. On foot you have hits and air.** (Changed 2026-12-04. It was one suit
meter that bites, falls and bad air all came off, and carbon "breathed" back
in: the user, "We should make a discrete amound of hits until you're dead.
Also, I'm not sure what is meant by breathe and why that heals the player. I
do think it make sense to have a bar of breathing air. That goes down. and
maybe when it reaches zero it take our discrete".)
- **HEALTH is five hits**, a pip each. A crawler's or a bat's bite takes
  one, a serpent's two, a long fall one or more. The last one kills you:
  the ship grows you a new body, and what you carried lies where you fell
  (*Dying, and going back for it*). Hits come back one at a time aboard the
  ship, at a trader's stall and in a module, and the Leech stone gives one
  back for every third kill. Nothing else heals.
- **XP and levels** (the user, 2026-12-05: "Let's add xp that you earn
  after defeating an enemy and then players can level up."). Every kill,
  with the blade or by the Spines stone, is worth XP: a bat 5, a crawler 10,
  a sea serpent 30, shown in the pickup feed ("+10 XP"). Level 2 takes 50
  in all, then 100 more, 150 more and so on (level 10, the top, is 2,250).
  Each level is one more hit of health; reaching one fills your health,
  says so in a banner and sends a ring of gold light out from you. The
  level is not on the HUD (the user: "I don't think we need to show the
  level at all times. We can probably have it hidden in the inventory menu
  or something."): it heads the bag's Suit tab, LEVEL with the XP to the
  next and a gold bar. The health pips narrow as there get to be more. XP goes in the save and through a
  jump; a new game starts at level 1; dying costs none of it. My calls,
  unconfirmed: what a level gives (only health), the XP for each creature,
  the curve, the top at 10 (5 hits become 14), no XP for a cut of another
  player's on a creature of yours, and saving on a new level.
- **AIR is a bar.** It does not move on worlds with good air (the home
  world, jungle worlds); everywhere else it drains, at a rate set by the
  kind of world. It fills in the ship, at a trading post and in a module,
  and in the field the suit makes air from carbon (F: five carbon, a
  quarter of the bar). It never heals a hit. **Empty, it costs a hit every
  3 seconds** until you get back to the ship, a post or a module.
This is what makes worlds *different places to be* rather than different
colors, and what makes "how close can I land to that?" matter. Five hits, a
bite one hit, a serpent two, three seconds between hits without air, and
healing only where the air refills are my calls, unconfirmed (`hits`,
`biteHits`, `airHurt` in the debug panel).
*Not:* separate heat, cold and radiation bars; hunger.

**6. The pack is small, the hold is the bank.** The suit carries a limited
number of items. Boarding the ship empties the pack into the hold (carbon
stays with you — it is your air). A trader deals with the **whole hold** if
the ship is parked within about 600 units of the post, and only with your
pack if it is not: a good landing saves you ten walks. *Added 2026-11-27*
(the user: "You should be able to pay to retrieve your ship from a
station"): when the ship is parked out of reach, any trader will **have it
brought to the post for 40 credits** (the Buy tab). The locals lower
it out of the sky in a shaft of their colour onto the open end of the
post's paving, about three seconds, with everything aboard as it was (the
hold, the cows, the fuel); from then on the hold is in reach. So a bad
landing, or a long walk from where you left the ship, now costs money
instead of the walk back. Calls of mine, unconfirmed: the flat 40, that it
lands on the paving (in view from the stall) rather than beside it, that
the fuel comes as it is, and that it is only for a ship parked on the
world you are standing on.
*Not:* the bottomless inventory there is now.

**7. Failing costs what you are carrying, never what you have built.**
Crash, or run out of fuel adrift and call for rescue: you are set down with a
ship at the last post you traded at. Lose your last hit: the ship grows you a new
body. Credits and equipment are safe. The stake on every trip is the trip.
(Changed 2026-12-04: what you carried no longer vanishes. It lies where you
fell, or by the wreck, and you can go back for it: see *Dying, and going
back for it*. Run out of fuel adrift and it is still gone: there is nowhere
for it to lie.) *Not:* permadeath; a fee.

**8. The game saves itself.** On landing and on every trade. Loading puts
you back parked where you last landed, with everything you own. What you dug
is not saved in the first version; what you built is.

**9. One currency. Score is gone.** Credits are the only number. Charting a
world and landing on it first pay credits (the locals buy your survey), in
place of the old score bonuses.

**10. Fuel is made from carbon.** (Changed 2026-11-27: it used to refill
for free on every landing.) **Since 2026-12-07 the ship makes it by itself
while it is parked; F no longer does** (the user: "I feel like the fuel
system is a little weird", then picked this from four ideas). Parked and
not broken, the ship turns one carbon into 8 fuel every 0.6 s (about 13 fuel
a second; a stock tank fills from empty in about 12 s) until the tank is
full: from the hold first, and while you are aboard from your pack too, all
but 5 (one quarter of the air bar). On foot it goes on with what is in the
hold. The FUEL gauge says "Making fuel" while it does, and a notice says
what it made when it stops. Not in flight: adrift with an empty tank, the
carbon aboard is no use until you are down, so R (a rescue) is the way out.
F aboard only says how it works now. (`updateRefinery`, `REFINE_EVERY`,
`CARBON_KEEP` in main.cpp; the rate, the 5 kept and parked-only are my calls,
unconfirmed.) What follows is how it was before: The ship drops in with a little over what a shaky
landing takes (20 of the stock 160) and landing no longer tops it up. **F
held aboard** (or a press held on the FUEL gauge) turns carbon into fuel, 8 a
piece, one piece after another for as long as it is held, parked or adrift:
from the hold first, then the pack. (Until 2026-11-30 it was one press for as
much as the tank took, the pack first, so one press could be all your air.
See *The item bar*.) Carbon comes from cutting
plants (a tuft of grass gives 1, a flower 2 or 3, a tree 5 to 12), and from
crawlers and bats. So mining feeds flying, the carbon you
carry is both your air and your range, and a world with nothing growing (a
moon) is somewhere you bring your way home to. What keeps it from stranding
anyone: landed on under 6 fuel, **R calls a rescue** (as adrift with an empty
tank: the cargo is lost), and a rescue always sets you down on a world where
plants grow, with 20 fuel. Arriving in a new system after a jump starts with what the jump left in the tank, never less than 20
too. The tank is saved; a bigger tank is room, not fuel.
(Since 2026-12-07 a new game starts with the ship broken, and the traders
fill the tank when they mend it: see *The ship comes down broken*. The
20-fuel drop is now what a rescue, a jump and an old save get.)

**11. Drill beam I is the first thing you buy.** (Revised 2026-11-29: the user
asked to start the player off with a limited drill beam, "there is a cool down
and this will motivate them to get an upgrade but learn what it does early in
the game".) (Since 2026-12-06 the drill beam is not a tool of its own but
how the one beam digs: *What the hand tools are called*. Drill beam I, II
and III are still what a trader builds, and all of this is as it was.) You
start with a *starter drill beam*: it digs like the real one, but
after a burst of 24 bites (about a second and a half, two body-lengths of
tunnel) it overheats and locks for five seconds while it cools; short bursts
cool on their own. Burning ore heats it too. Every level overheats (the user,
2026-11-30: "overheating should be for all levels of the cutter"), but each
runs longer and cools faster: Drill beam I, the first purchase, about four
seconds of digging and 3.5 s to cool; II five and 2.5 s; III six and a half
and two. Drill beam I should be yours inside ten minutes: it costs 5
ferrite and 25 credits (150 and 10 ferrite until 2026-12-05, the user: "The
first drill beam 1 is too expensive we should make it cheap so the beginner
can buy it faster... Maybe like 50 credits"; then the same day: "Let's also
make drill 1 5 ferrite and 25 credits."). The tool bar at the
foot of the screen shows the heat. The line saying it has overheated shows
the first time only (the user, 2026-11-30: it was "annoying" every time);
after that the steam and the bar's "Cooling" say it. (Trade::cutterBurst; CUT_COOL_* in
main.cpp.)

**12. Every system is winnable by construction.** Recipes never name a
crystal a system might not have. They ask for the *home crystal*, the *moon
crystal* (the home world always has a moon), and *far crystals* — any kinds
from the system's other planets. The generator guarantees at least two kinds
of far crystal; the star drive asks for some of *every kind the system has*,
and the panel lists them by name.

**13. Landing stays yours.** No upgrade in the first version makes landing
easier. What you buy changes where you can land and how long you can stay,
not how well you fly.

**14. An objective line, not a quest system.** One line on the HUD that
always says the next rung ("Take your carbon to the trading post and sell it", "Bring
back moon crystal"). No dialogue trees, no quest log, no story. (Since
2026-12-02 it shows in full when it changes and on landing, then dims to a
smaller line: the HUD keeps to the suit and what the moment needs.)

**15. No building in the first version; combat is two creatures and one
weapon.** You place nothing in the world. (*Revised 2026-11-30:* you can now
build modules. See *Modules*.) *Revised 2026-11-25* (the user:
"We should add a light sword for attacking hostile creatures. It slashes in
any direction your mouse is pointing. We would have to add some hostile
creatures that come out at night."): the night has **crawlers**, the caves
have **bats** day and night, and you have a **blade** to fight them
with (see *Night*). 2026-11-25, the user again: "I think the sword should be
the same button as the laser. You have to equip it when enemies are near.
Right click can be for opening chests or something. In the caves there
should be some enemies in the day. e.g. flying bats. I'm kind of going for
hallow knight vibes here." So the blade is the other hand tool (beside the beam), and
the right mouse button is kept free for interacting with things. (Since
2026-12-03 it opens a chest: see *Chests and galaxy stones*.) That is all the
combat there is: nothing shoots, a bite takes a hit (decision 5), and
whether players can hurt each other is
still undecided. Building is still a real direction (see *Parked*).

## Worlds: why you cannot just walk around

The air bar (decision 5) drains by the kind of world (the heat and the cold
use up air too: the suit spends it keeping you alive). Times are for a
stock suit; each level of **Seals** adds the stock time again (2x, 3x, 4x).
After that, a hit every 3 seconds: five hits is 15 seconds more.

| Kind of world | What is wrong with it | Stock air lasts |
|---|---|---|
| Temperate (home), Jungle | nothing | forever |
| Barren (the moons) | no air | about 3 minutes |
| Ice | cold, worst in the dark | 4 minutes in sun, 90 seconds in the dark |
| Desert | heat, only in the sun | 90 seconds in sun, forever at night |
| Exotic | the air itself | 90 seconds |
| Volcanic | heat, everywhere | 1 minute |

Two rules make this more than a timer:

- **Heat follows the sun.** Worlds here do not spin, so day and night are
  places, and the line between them creeps round as the world orbits. On a
  desert you land on the night side and work until sunrise reaches you; on
  an ice world you chase the light. The sky already tells you which is which.
- **Underground is shelter.** In a cave or a tunnel you cut yourself, heat
  and cold drain at half rate. Digging in is a way to stay longer. (It does
  nothing for no air or bad air.)

### Falling

(The user, 2026-12-03: "Let's add fall damage at certain velocities for
the walking player." The numbers are my call.)

- **A hard landing takes hits**, like a bite. What counts is how fast
  your boots hit the floor, straight into it: up to 5 units a frame does
  no harm (a jump lands at 3; on the home world that is a fall of about
  125 units, four times your height). Past that the harm grows with the
  square of the excess, and is counted in hits (since 2026-12-04; it was a
  share of the suit meter, and a bump under a twentieth of that is still
  nothing). Measured on the home world: a fall of 150 units costs
  nothing, 200 and 260 one hit, 340 two, 430 four, and about 470 all
  five (the last one kills you, as any hit does).
- **It is the speed, not the height.** On a low-gravity moon you can drop
  much further; on a heavy world less. Fire the jetpack on the way down
  and you land softer (late is better than early: the stock pack only
  just beats the home world's gravity, so burnt early it is gone before
  the ground comes). Coming down on a slope glances off it, and a slide
  that runs into level ground is not a fall.
- **Water takes it**: fall into water deep enough to swim in and it costs
  nothing; into a shallow pond, less by how deep it is.
- A hard landing kicks up the ground either side of the boots; one that
  hurts flashes red at the screen's edges, as a bite does.
- (`fallSafe`, `fallHurt` in the debug panel. `Module._debugDrop(angle,
  height)` drops you from a height; `GAME_DUMP.fall` is the last landing,
  `[speed, hits it cost]`.)

## What grows: the world is the biome

(Decided 2026-11-29. The user: "I think you're right about the planet being
the biome", and "randomized sort of fractal plants that are different on
various planets".) A world is one place: there are no regions inside it, no
biome map. What tells one world from the next, on the ground, is what grows
there.

- **Every world grows its own species.** One or two low plants and, on most
  worlds, a tree, grown from the world's seed: the same for everyone who
  lands there, and found nowhere else. A species is a recipe (how many
  times it branches, at what angle, what its tips carry) inside one of
  seven families: stalks with flowers, ferns and palms, trees and bushes,
  firs, cacti, corals and thorn bushes, mushrooms. (src/world/flora.h;
  tools/flora_sheet.cpp draws a sheet of them.)
- **The kind of world steers the recipe.** Temperate: broadleaf trees and
  firs over flowers and ferns. Jungle: palms, weeping trees and giant
  mushrooms, everything bigger. Desert: cacti, each standing alone. Ice:
  firs and bare frost trees. Volcanic: charred skeletons, and often no
  tree at all. Exotic: anything, in its own hue. Nothing grows on a moon.
- **Trees stand in woods.** Stretches a few screens long where the tall
  species grows thick, on ground plants like, with single trees and small
  stands between. How much is wooded goes with the kind: most of a jungle,
  about a third of a temperate world, a little of an ice world, none of a
  desert or a volcanic world. The drop-in point and the trading posts stay
  open ground.
- **A wood is the best place for carbon.** A tree takes about a second and
  a half to two of the beam and gives 5 to 12 carbon by its size; it is
  back in a few minutes. Per second of beam that is no better than
  flowers: the gain is that the next one is a step away.
- **You walk through a wood, not past it.** Most trees stand behind the
  walking line, some in front; you pass behind those, leaves and all
  (2026-12-02: they used to be split, trunk in front and leaves behind
  you, which the user found wrong).

Not built, on purpose for now: trees do not stop the ship from landing,
woods are not darker or more dangerous at night, and nothing but carbon
comes from a plant.

## Warp

(2026-11-30. It replaced the time warp, which ran the whole system faster
and so could not work online, where everyone shares one clock. The user's
note: "a warp feature that can only be used in space, that increase their
velocity but then reduces it back to what it was before the warp started.
Ideally it takes them along their current trajectory faster rather than
increasing their velocity.")

**T** in open space runs the ship ahead along the way it is already going:
x4, T again for x16, T again for off. It is not made to go faster. Each
frame it covers that many frames of its own coasting flight, and when the
warp ends it is moving, against the worlds round it, as it was when the
warp began (bent only by what those worlds' pull did on the way). It eases
up to speed in about a second and back more quickly. No fuel.

- **Open space only.** Out of the air and well clear of every world and of
  the star. Steering ends it. So does coming up on a world: it stops about
  nine seconds of closing speed short, which leaves room to turn and burn.
- **The worlds keep their own time.** Only the ship runs ahead, so it works
  online and nobody else's clock moves. A world is still where it was when
  you arrive: aim for where it is, not for where it will be. (The map's
  predicted path still assumes ordinary flight.)
- **"The way it is going" is against the worlds.** Everything in a system
  is swept round the star together, the home world at some 60 units a
  frame, far more than a ship makes against it. The warp leaves that
  shared motion out, or a ship would run away from its own planet
  sideways. Near a world it follows its path round that world (an orbit,
  an escape), faster.

Measured (seed 6): 46 units a frame against the worlds, x16 for ten
seconds, went 409,000 units, 4 degrees off its heading, and came out at 40
(the home world's pull had slowed it).

## The approach autopilot

(2026-12-07. The user: "We should probably have some auto pilot type thing
when we're approaching a planet because it's too easy to crash into a moon.
Maybe it auto sends us into an orbit around the planet or something.")

Coming up on a world out of open space, the ship **takes itself into a low
orbit round it and holds that orbit** until you steer. The HUD says
"Autopilot: Making orbit", then "Holding orbit".

- **It comes on by itself** when the ship is closing on a world from above
  its orbit height, on a path that would come down near it, a braking
  distance out (further the faster you are closing). Not on the way up from
  a world (the start, a lift-off), not with an empty tank, and not again for
  a world you just took the ship back from until you have been away from it.
  Of two worlds it could be for, the one the ship reaches first (a moon
  with its planet behind it is the moon), and while it is still on the way
  in, a world the ship will now reach sooner takes over (a moon in the way
  of a planet). Now and then, coming at a moon with its planet close
  behind, it brakes for the planet first and the ship misses the moon: safe,
  and P near the moon asks for the moon.
- **Steer to take the ship back** (W, A, D or the stick): any fresh press.
  A key already held when it came on counts once it has been let go. **P**
  turns it off, or on for the nearest world within four orbit heights
  (refused in the air or near the ground: "too low"). On a phone, the
  **Auto** pill in the top row is P.
- **It flies with the ship's own engine and turning**, so it burns the
  fuel you would. Making orbit: about 6 to 15 fuel at a moon, 13 to 20 at a
  planet from 30 to 40 units a frame, 38 from 100. Holding: 0 to 1 fuel in
  five minutes. Runs dry: off, "the tank is empty".
- **The orbit:** just over the highest peak (12% plus 300 units) or 10%
  over the top of the air, whichever is higher. How it gets there: it burns
  toward the one path that just grazes that height at the orbit's speed, so
  far out it is a small sideways push and close in the braking burn.
- **Round a moon it always goes the way that holds:** against the way the
  moon goes round its planet. An orbit turning the other way is torn apart
  by the planet within a minute or two. And it holds not a circle but the
  one closed path the planet's pull leaves alone (a slight oval, worked out
  for the world when the autopilot comes on); a plain circle round the home
  moon wandered into the peaks.
- **Warp:** none while it is making orbit or trimming it ("No warp while the
  autopilot is making orbit"); once it rests in orbit, T as you like. A warp
  aimed at a world now also stops where the autopilot would come on, so the
  ship is never handed back closer than it could brake.

**Changed on the way, for every ship (my call, not asked for):** the
worlds run on fixed circles, so a world never feels the other planets or
(for a moon) the star the way a free ship does. Beside a world, that
difference was a push from nowhere on the ship: beside the home moon as
strong as the planet's own disturbance, and nothing stayed in orbit
through it. Now a ship beside a world is carried as the world is, and
feels only the true tides of the others (Lander::gravityAt, carryOf). Far
from every world nothing changes. Flying past worlds, landing and taking
off feel the same; only coasting near a world for minutes is different.

Not built: an autopilot that lands, or one that flies you from world to
world.

## Wind, and a camera that eases back

(Both from the user's notes, 2026-11-30.)

- **Every world with air has wind.** It blows one way round the world and
  comes in gusts some 700 units from one to the next, moving downwind.
  How windy goes with the kind of world: a desert most, then ice,
  volcanic, temperate, and a jungle least; an exotic world anything; a
  moon none. You see it as thin pale strokes in the air near the ground,
  each drawing itself downwind, some curling once round into a loop, and
  in the grass and the plants, which lean with it and move further and
  faster in a gust: grass and low plants once every 3.5 s in still air,
  down to once every 1.6 s in the hardest gust on the windiest world; a
  tree at about half that pace, so it sways where the grass shivers.
  (The user, 2026-12-02: "some of the trees shake a little too fast in
  the wind." They did, and worse the longer a game had run: the speed of
  the movement was the frame clock times the wind's strength, so every
  change in the wind jumped every plant. They move by a clock of their
  own now, which a gust runs on faster.)
  It is off the shared clock: online, everyone sees the same gust. Rain
  slants with it and snow is carried by it (below); it moves nothing
  else yet (not the ship, not smoke).
- **Stand still and the camera eases back.** On foot, after four seconds
  without moving, firing or cutting, it pulls out slowly to 0.6 of the
  usual zoom (most of it over the next ten seconds) to show more of the
  place, and comes back in under a second when you move. Not while
  trading or on the map. (`idleAfter`, `idleZoom`.)

## Rain and snow

(The user, 2026-12-02: "Let's add rain and snow".)

- **A world with air has weather.** Rain or snow comes in fronts: bands
  some 22,000 units from one to the next that travel downwind round the
  world at about 55 units a second. At any one place that is a couple of
  minutes of it, then a break of about five (now and then a far longer
  one), and no two spells alike: some only spit, most pour. How much of a
  world is under a front at a time goes with the kind of world: a jungle
  about half, an ice world a third, a temperate one a quarter, a desert
  one part in twenty-five; an exotic world anything up to half, and one
  in three of them never; a volcanic world and a moon never.
- **Snow falls where the ground is snow.** On an ice world that is
  everywhere. On any other world whose peaks are capped with snow it is
  up in the cap: climb a mountain in the rain and it turns to snow at the
  snow line. Everywhere else it is rain.
- **It is something to see, and nothing more yet.** Drops and flakes fall
  behind you and in front of you and land on the ground you stand on;
  rain splashes there and rings the water; the wind slants the rain and
  carries the snow; the sky and the far ranges go grey and the light goes
  dull. Nothing gets wet, cold or slippery: the suit, the ship, what
  grows and what comes out at night are all as they were. None of it
  falls underground, or inside a module you are standing in.
- **It is off the shared clock**, like the wind: online, everyone at a
  place is under the same sky, down to the same drop.
- (`weather`: how much of each world is under it. `weatherNow` and
  `weatherKind` pin it where you are, for looking at it.)

## Fish

(The user, 2026-12-02: "Let's add fish in that water bodies." The rest of
this section is my call.)

- **Water has fish in it.** Any pond, lake or sea 24 units deep or more
  can have a school: three to eight small ones (a hand long, 8 to 18
  units) that swim back and forth along their stretch of water one behind
  the other, rising and sinking as they go, turning back where it shoals.
  About six stretches in ten (of 260 units each) have one. Water 70 deep
  or more has the odd big one as well (about three times the length, a
  darker back), alone and lower down, about one stretch in five.
- **Every world has its own kind.** Its length, how deep its body is, its
  tail (forked or not), its back fin, a band behind the head or none, and
  its colour all come from the world's seed; the colour is taken from the
  far side of the wheel from that world's water, so it shows.
- **They keep clear** of a swimmer, of a ship afloat and of a sea
  serpent: in deep water a gap opens round you as you swim through them.
  In water too shallow to go over or under you, they hang back, and one
  whose way takes it past darts by.
- **Now and then one leaps**: a small one swims up, clears the surface in
  an arc once or twice its own length high, and drops back in, with a
  splash and a ring each way. About one fish in twelve every eleven seconds, and only
  where there is water to come down in.
- **They are scenery.** Nothing eats them, nothing catches them, and they
  are worth nothing, yet. They are off the shared clock like the rain:
  online, everyone at a pond sees the same fish in the same places, and
  nothing is sent.
- (`fish`: how many schools, 0 for none. src/entities/fish.h.)

## Night (and the caves)

(The **blade** was called the light sword until 2026-11-30, when the user
said: "instead of light sword, let's call it a blade". Their earlier words
below are quoted as they were said; the code still says sword.)

Worlds do not spin, so night is a place (see *Heat follows the sun*): the
half of a world facing away from the star, and the line creeps round as the
world orbits. On every world with life on it — not the airless moons —
**crawlers** come up out of the ground there after dark, and the natural
caves have **bats** whatever the hour. Built 2026-11-25; the rules below
are first passes. The user's: crawlers at night, bats in the caves by day,
a blade that cuts toward the mouse on the beam's button and has to be
drawn, right-click left for interacting, the Hollow Knight feel. The rest
is my call, not yet confirmed.

- **They come to you.** While you are out on foot where the sun is well
  down, one comes up every five to nine seconds, 430 to 650 units off to
  one side (out of shot at the ground zoom), up to two at a time at dusk
  and four in the dead of night. They stalk you along the ground a little
  slower than you run, crouch when they are close — low, jaw open: the tell
  — and pounce.
- **A bite takes a hit** (of five; a serpent's two), with a moment after
  each (1.2 seconds) in which another can't land. The fifth kills you
  (decision 7: what you carried lies where you fell, equipment is kept).
  (Until 2026-12-04 a bite was 12% of the one suit meter.)
- **Bats** hang beside about a third of the stalactites in the natural
  caves (not on the airless moons). Come down into their cave within about
  200 of one and it drops off the ceiling, circles above and to one side
  of you, holds still with its wings high and its eyes flaring — the tell —
  and dives straight at where you were. A bite is two thirds of a
  crawler's. One cut kills it; its roost stays empty for eight minutes (it
  was three: the user, 2026-11-30, "Bad guys respawn a little too quickly
  in the cave"; the `batBack` knob).
  Bats never fly out into the open air. Seen from the front: dark wings
  and a pale mask with dark eye holes, which is what reads in an unlit cave.
- **Sea serpents** hunt whoever swims in deep water (the user's note,
  2026-11-30: "Sea Monsters in the water"; the rest is my call). Deep
  means 110 units or more: a sea, not a lake or a pond (the home world of
  seed 6 has two such seas, 260 and 270 deep). One comes after six to
  thirteen seconds in the water, from 250 to 520 units off to one side and
  below. It circles some 170 away, stops and rears back with its jaws open
  and its eyes alight (0.6 s: the tell), and lunges straight at where you
  were. A bite is one and a quarter crawler's. Three cuts of the blade
  kill it, for 6 carbon, and none comes for five minutes after. It never
  leaves the water and cannot reach the shallows: getting out is always
  an answer, and six seconds after you do it goes. One at a time. (The
  `serpents` knob; src/entities/serpent.h.)
- **The blade** is everyone's from the start (a new player can land
  at night). It is the other hand tool: **Q** swaps the beam and the
  blade, and **1 / 2** pick one (the item bar), so you **draw it**
  when something comes for you (the game says so, at most every 25 s, when
  something is coming and the blade is not out). Drawn, it is always out:
  held lit at a guard in your hand (the user: "When your light sword is out
  it should be always out and should be brighter when it swings"). Drawing
  it ignites it like a light saber (the user: "it should extend out like a
  light saber"): the blade shoots out of the hilt in 0.22 s; putting it
  away slides it back in. 2026-11-27, the user: "make the sword a bit
  better and maybe follow the mouse. And even turn around when you're
  facing the opposite way. Also the swinging of the sword should be more
  narrow." So, held, **the blade points at the mouse** (it comes round
  after it quickly, over the top on a big move), and **you turn to face
  the mouse**: walk away from it and you back off, still facing it (not
  while sliding, which goes feet first). 2026-11-28, the user, having
  played that: pointing at the mouse is "great when you're fighting but I
  think after a while without swinging it the player should hold it in a
  more normal position (e.g. how it was before) but maybe he still turns
  toward the mouse. But when you swing it's going to be pointing wherever
  your mouse is and stay that way for a while before returning to the
  normal sword holding position." So the blade is **carried at the guard**
  it had before (the arm forward, the blade up and forward), and you still
  turn to face the mouse. **A cut puts the blade on the mouse**, and it
  stays pointed at it, following it, for 3 s after the last cut, then goes
  back to the guard in under half a second. Each click of the mouse button is
  one cut across the line to the cursor, any direction, flaring bright: a
  short chop, 40 degrees either side of the line (it was 75), 0.17 s
  across, then 0.1 s back to pointing at the mouse. A click during the
  return cuts again at once; a click during the cut is kept and cuts again
  the moment it ends (no dead time after a swing — the user saw a delay
  there); the second of two quick cuts comes back up the way the first
  went down. It reaches about 46 units past your chest and catches what
  is within 48 degrees either side of the aim, measured to the target's
  edge (it was 80 to its middle: you now have to point at what you cut).
  A cut knocks a crawler back; the second kills it. Calls of mine,
  unconfirmed: the narrower catch as well as the narrower look, backing
  off instead of turning (at the guard too), the alternating cuts, the
  slimmer cutting blade, the 3 s the blade stays on the mouse (the
  `swordReady` slider).
- **The Hollow Knight feel.** A hit freezes the fight for an instant
  (0.06 s: you, the crawlers and the bats; the world goes on) and pushes you
  back off what you hit. Cutting **down** onto something while you are in
  the air bounces you up off it — a pogo — about as high as a jump.
- **A kill leaves carbon** — 2 from a crawler, 1 from a bat. Carbon is air
  (decision 5): fighting pays back a little of what it costs.
- **Shelter.** None come up near a trading post (450 along the ground),
  and one that reaches the edge of its paving (215 either side of the
  stall, a kerb in the locals' paint and a lamp at each end) digs back in:
  a post is safe ground at night. The paving is also why the beam won't
  dig there. None come up while you are underground (they will follow you into
  a hole they can drop into). They stop at the water's edge. In the ship
  you are out of reach; they give up after a few seconds.
- **Dawn.** When the sun reaches a crawler it digs back in.
- **They are yours alone.** Online, other players do not see your crawlers,
  your bats or your blade: not shared yet.

Tunable on the debug panel: *Night crawlers* (0 = none, 1 = as above),
*Cave bats* (0 = none, 1 = a third of the stalactites) and *bite*.

**The caves are dark** (the user, 2026-11-25: "only lit in your immediate
surroundings and more by your light sword … some material to buy some kind
of light source … maybe flares"). Underground you see only what your lights
reach: the suit lamp (a small pool), the blade when drawn (a wider
one, thrown the way the blade points: further ahead of it, less far behind
— the user, 2026-11-27: "it should light more in the direction you're
pointing the sword, and less on the other side"; it swells only a little on
a cut, eased, after the user found the bigger swell "flickery"), what glows
down there, and **flares**. Any trader makes them to order:
3 for 2 carbon, 1 ferrite and 10 credits, up to 12 carried (saved with the
game). **3**, or a press on the Flare slot of the item bar, throws one
toward the aim, whatever is in your hand (G, the key it had first, still
does); it bounces to rest and burns red for
about half a minute, lighting a wide stretch of cave; at most 8 burn at
once. They work on the surface at night too. Flares are something you buy
(the user, 2026-11-30: "I think flares should be something you buy", when I
proposed free refills at the ship and at a post). Calls of mine, unconfirmed:
the recipe and numbers, flares not shown to other players online, and a
one-time notice the first time you go down without light. Debug panel:
*Caves: darkness* (0 = off) and *+6 flares*.

**Night is dark too** (the user, 2026-12-04: "We should make it dark at
night like it is in the caves. I'm not sure how this would work exactly.").
Where the sun is down, the land is as a cave is: the ground and everything
standing on it — trees, plants, cows, a post, a crawler, you — goes all but
black, except what a light reaches. The sky does not: it keeps its night
colour and its stars, so the land and its trees stand against it as black
shapes, which is how you find your way; and open water keeps the sky's
light on it, so a shore shows. It comes on through dusk (from the sun just
under the horizon to well under it; at once on a world with no air). It is
the caves' own dark, with the caves' lights: the suit lamp, the blade,
flares, the jetpack's flame, a module's lamp, the beam's end, hot
rock. Night adds:

- **Your ship** carries a lamp under it, thrown down past the tail (260
  units to the sides, half as far again downward), and its engine's flame
  lights the ground while it burns. Parked, it stands in a pool of light
  you can walk back to; flying low, you see the ground under you.
- **A trading post** is a lit island: the lantern on its mast lights the
  paving (330 units) and the stone lamp at each end its edge (120). You
  see one from far off, in the air or on foot.
- **Other players'** lamps, blades and ships light the dark as yours do
  (in the caves too, now).
- **A crawler** out of your light is its two eyes, coming.
- **From the air** it lifts: as the camera pulls back in flight (under
  about half the ground zoom) and on the climb out of the sky, the land
  comes back to the dim blue it was, and the night side of a world seen
  from space is unchanged.

The first time you are out on foot in the full dark the game says the
blade is a light ("2 draws it"). Mine, unconfirmed, is everything past
"dark at night like the caves": that the sky and the water stay lit, which
things are lights and how far each reaches, the eyes, how quickly dusk
comes, that it lifts from the air, and that it is as black as the caves
(the *Night: darkness on the land* slider, `nightDark`: 0 puts night back
as it was). Looks and finding your way only: no rule changed (crawlers,
posts and the suit are as they were).

**The posts shut at night** (the user, 2026-11-25: "make the towns closed at
night so you can't buy stuff at the shop"). A post closes when the sun at it
is a little below the horizon (`Outposts::CLOSE_SUN`) and opens at dawn: the
shutter comes down over the stall, a sign with a moon on it goes up, the
trader goes into the hut and the others go home. No trading at all — not
buying, not selling, not from the hold; a trade open at nightfall is closed
("... is shutting up for the night"), and E at the stall says so. Since a
world's day is its year (twenty-odd minutes at home), a night is a long
wait: the way round it is a post on the day side. My calls, unconfirmed:
the lantern stays lit and the post is still safe from crawlers; the suit
still refills at a shut stall (closing a shop should not strand anyone on
a hostile world); a new player is dropped by a post with daylight ahead of
it (see *The first ten minutes*), so the first sale is not blocked by the
hour; the HUD's trader line says "shut".

## Infested worlds

(The user, 2026-12-08: "We should create some enemy in the galaxy. Some zerg
like growth, or robots that take over or both. Maybe when you go to planets
with green atmospheres that's the enemy and when you detroy the last one. The
planet returns to blue skys and the villagers thank you." Then: "we can call
them infested planets." That is the brief: a growth, a green sky, nests to
destroy, the sky coming back, the thanks. Every number and every other choice
below is my call. No robots yet.)

- **Some worlds are infested.** A growth has taken them: a few **nests**
  rooted in the ground, and the whole sky gone a sick green, by day and at
  dusk, from the ground and from space. The world's kind says so (HUD and
  map: "Ice world, infested"), and coming down into its air the first time
  a banner does.
- **Which worlds.** About three in ten of the worlds with air, never a
  system's home world, never an airless moon (the sky is the sign). It
  follows from the system's seed alone, so it is the same for everyone and
  no world's ground, plants or posts changed. About half the systems have
  one or more. System 1, where everyone starts, always has one: Core, the
  ice world.
- **Nests.** Three to five on a world, spread round it on dry, fairly level
  ground, at least 1,000 units from a trading post and 2,500 from each
  other, so you fly from one to the next. A nest is a dark plum heart about
  twice your height with lit green sacs on it, thorns on top, and roots
  creeping 280 units along the ground either side. At night the sacs are the
  light you find it by. The beam will not dig the ground under a living
  nest.
- **Cutting one out.** The blade, 10 cuts. The sacs go out one for every
  two cuts, so you can see how far along you are. Nothing else hurts it.
- **It fights back three ways.**
  - *Its brood*: crawlers in the nest's colours come up out of the ground
    beside it while someone on foot is within 520 units, by day as well as
    by night (the sun does not send them back down). Two out at a time, a
    third once the nest has been cut, a new one every 8 s or so. Two cuts
    each, like any crawler; they die with their nest.
  - *Its fliers* (the user, 2026-12-09: "I think there should be flying
    enemies around the nest because it's too easy to bounce on it until you
    destroy it by slashing down." The numbers are mine): two of them rise
    out of the nest and circle 100 units over it while someone on foot is
    within 520. Come within 340 of that point and they come for you the way
    a cave bat does: hover above and to one side, hold still with their
    lights flaring (0.5 s, the tell), dive. A dive bends after you for its
    first 0.3 s, so bouncing on the nest does not get you out of its way.
    They take turns, 2.2 s apart, so standing still costs a hit about every
    3 s, as one cave bat does. One cut kills one (5 XP, 1 carbon); the nest
    sends up another 6 s or so later. They die with their nest, and go back
    down into it 8 s after everyone has left. They are the cave bat's code
    with another life (`Bat::rise`, `Bat::brood()`), so online they go to
    the others as bats do.
  - *Its burst*: stand within reach of its heart and it swells and lights
    up for 0.9 s (the tell), then bursts: a hit for anyone still within
    about 105 units. It cannot burst again for 3 s. So: step in, let it
    swell, step back, then go in and cut while it cannot.
- **The sky clears as you go.** With each nest gone the sky is a little
  less green (from all the way sick to a bit over half with one left); with
  the last it clears over 9 s to the world's own sky, and the banner says
  the world is free. A dead nest sinks to a grey husk and its roots wither.
- **The people thank you.** While their world is infested a trader greets
  you with a plea and how many nests are left. Ask "Where are the nests?"
  and the trader says how far the nearest one is and which way, and puts a
  mark on it (it moves on to the next as each dies). The panel stays up for
  the answer: at first it shut at once and all there was to see was a small
  tag at the edge of the screen (the user, 2026-12-09: "it flashes the
  screen and disapears").
  The first trader you talk to once the world is free thanks you and gives
  300 credits, once a world. For two minutes after it is freed everyone at
  a post waves; after that they all wave when you come up, not the trader
  alone.
- **What it gives.** A nest: 25 XP and 6 carbon. Freeing the world: 100 XP
  more, and the 300 credits. Brood: 10 XP and 2 carbon each, as crawlers.
- **The HUD.** On an infested world a Nests row stays up: how many are
  left and how far the nearest is along the ground.
- **Shared, and kept.** Online the nests are part of the world like its
  tunnels: every cut goes to the others there and into the system's log,
  so a world freed by anyone is free for everyone, and you can take a nest
  down together. The XP and carbon go to whoever makes the cut; the thanks
  is each player's own. Your saved game keeps which nests you know to be
  gone (not a half-cut one: it heals), and tells a shared system's log if
  it does not know.
- **Not yet:** nests do not grow back or spread; nothing marks infested
  systems on the galaxy map; the world map does not show the nests; the
  robots; anything a freed world gives beyond credits and XP.
- (`infest`: 0 for none. src/world/infestation.h, and "Infested worlds" in
  main.cpp. Hooks: `Module._debugInfested(nth)`, `_debugNest(i, off)`,
  `_debugCutNest(i, n)`; `GAME_DUMP.infest`.)

## Chests and galaxy stones

(The **galaxy stones** were called charms for a few hours on 2026-12-03,
until the user said: "Let's not call them charms. Let's call them galaxy
stones". Their earlier words below are quoted as they were said; the code
still says charm.)

The user, 2026-12-03: "This game needs more fun. I'm thinking the caves
should be deeper with some rewards like space chests that have unique swords
and weapons and maybe something similar to Hollow Knight charms. Kind of
like infinity stones spread out across the universe. This way players can
coop and explore caves. There needs to be some tougher enemies down there
too. I think we should also add an armor system. Helmet, Suit, and shield
maybe?"

What that fixes: until now everything you own was bought at a stall with the
recipe showing. Nothing was **found**. A cave was somewhere to mine, with
bats in the way.

The order we agreed (my proposal; the user: "ok, lets do it"):

1. **Chests and galaxy stones in the caves there are today.** Built
   2026-12-03: this section.
2. Tougher things in the caves, and a guardian over the best chest. Not
   built.
3. **A deeper layer under the caves.** Built 2026-12-03, ahead of step 2:
   see *The deep* below. (The user, 2026-12-03: "how deep are caves? Are
   they still pretty shallow. Could we have deep complex cave networks like
   minecraft?")
4. Unique blades. Not built.
5. Armor: helmet, suit plating, shield. Not built.

The user's: chests in the caves with rewards in them, stones that work like
charms, spread across the universe so there is a reason to go looking, the
name **galaxy stones**, that they are **round stones, not cut gems** ("I
actually like the round stone look. We don't need to make them gems"), that
they have **rarity** ("We should add rarity to the stones if we can"), and
**you may dig straight to a chest**
(2026-12-03: "This isn't really an issue in minecraft. Digging is hard and
annoying so maybe we shouldn't worry too much about people cutting
ahead."). So no rock the beam cannot dig. For the deep: **a shaft
may be deeper than the jetpack can climb** ("I think we can have a shaft
deeper than the jet pack. They'll have to carve into the wall to make
another launch spot."), and **no cave map and no trail** ("We don't really
need a map or trail."). Everything else below is my call, not yet
confirmed.

**Chests.** Most natural caves have one in the lowest room of the cave
proper (never the hall just inside the mouth), 150 to 650 units down. The
network under a cave (*The deep*, below) has more: one in the **vault** at
its bottom, and one in about half of its other dead ends. The home world
has 38, the deepest 2,200 units down (it had 12 before the deep was built).
A shut chest gives no light: you come on it with your lamp or a flare. (It
used to glow pale violet, so you saw it from across a dark room; the user,
2026-12-04: "I don't think chests should glow. It's a little too obvious."
Its seam and lock keep a touch of violet, or brass straps on a gold one.)
Within 62 units with nothing between you and it, **E**
opens it (so does a **right click**, and on a phone the Use button says
**Open**): the lid swings up, a shaft of light comes out, and what it held
rises out of it. The scanner does not show chests: finding one means going
down. What grows beside a chest stands behind it, so it is never hidden.

- **Yours alone.** A chest you have opened is open for you; online, every
  player finds it shut and opens it for themselves. Two players in a cave
  both get what is in it, so nobody races a friend to the chest. An opened
  chest stays open: they do not fill up again.
- **The first chest you ever open holds a galaxy stone**, whatever chest it
  is: this world's common one, or better if the chest can hold better.
- **How rare a stone a chest can hold goes by where it stands.**

  | Chest | Which | Can hold |
  |---|---|---|
  | **Gold** (brass straps; gold light when opened) | the chest in a network's vault, when that is 1,300 units down or more. On a world with no vault that deep (a small moon's networks stop sooner), its deepest vault's; with no vault at all, the one chest that stands deepest | legendary, rare, common |
  | Violet, in a vault or a crystal room | the other vaults, and the crystal room of a cave proper | rare, common |
  | Violet, 600 or more down | four in ten of the rest | rare, common |
  | Violet, shallower | four in ten of the rest | common |
  | Violet | the other six in ten | no stone |

  A chest gives the rarest stone it can hold that this world has and you do
  not. If you have them all it holds credits, more the better the chest:
  45 more for one that could hold a common stone, 90 for a rare, 135 for a
  gold one, which is about 400 to 500 at the bottom of a deep network. The
  home world has 5 gold chests (of 38); over 30 star systems a world has 3
  as often as not, and a small moon often none of its own, so its deepest
  vault stands in.
- **The other chests** hold credits, more the deeper the chest stood (60
  to 110 near the top, 320 to 370 from 1,650 down), and one of: 3 flares, a
  few of the world's crystal, calcite, or glowcap, up to twice as many at
  the bottom of a network. Never gold: gold moves the objective on and
  belongs to Collector II.

**Galaxy stones.** Eight of them: three common, three rare, two legendary.
Each changes how one thing you already do works; none is a bigger number on
its own. A round stone in its own colour with its sign on it; a rare one has
a blue rim, a legendary one a gold rim, and its name is written in that
colour.

| Stone | Rarity | What it does | The number |
|---|---|---|---|
| **Lantern** | common | your suit lamp lights the cave round you | 253 units, was 115 and almost too dim to see by |
| **Soft tread** | common | bats sleep until you are close; fewer crawlers come | bats wake at 0.42 of the distance; crawlers take 1.8 times as long |
| **Deep breath** | common | carbon gives twice the air | 5 carbon fills half the air bar, was a quarter |
| **Leech** | rare | kills give hits back | one for every third kill (was 8% of the suit meter a kill, before hits) |
| **Long edge** | rare | the blade is longer and reaches further | x1.35 |
| **Coolant** | rare | the beam digs longer and cools faster | heats at 0.6 the rate, cools in half the time |
| **Spines** | legendary | whatever bites you takes a cut for it and is thrown back | one cut: kills a bat, half kills a crawler |
| **Updraft** | legendary | a second jump in mid-air | one, until you next stand, climb or swim |

- **Two are set in your suit.** The bag's Suit tab (Tab) has a GALAXY STONES row once
  you own one: the two that are set, then the rest, "n of 8 found". Pick
  one to see what it does and how rare it is, and **Set** it or **Take
  out** the one that is there.
- **Changed only aboard your ship or inside a module.** Out in a cave you
  go with what you set. That is the choice: light, or a second jump, or
  the blade. (It also gives a module dug in near a cave a job.) A stone you
  find is set straight away if a slot is free.
- **Each world has three of the eight: one common, one rare, one
  legendary**, set by the star system's seed. Any three worlds in a row
  have every common and rare one between them, and any two have both
  legendary ones. So the home world cannot give you everything.
- **Kept.** Stones and opened chests are stored beside the saved game
  (`visitor:charms`; opened chests per star system). A blackout does not
  take them, a jump to another star keeps them, a new game clears them.

Calls of mine to check in play: eight stones and what each does; which are
common, rare and legendary, and that rarity means *where it is found* (one
stone, one rarity) and not a stronger copy of the same stone; three tiers;
the gold chest that shows before you open it, and that every vault 1,300
down has one (a world has one legendary stone, so the second gold chest you
open there holds credits); two slots; changing only at the ship or a
module; how many chests a network has; that chests do not refill; that the
scanner does not show them; the words Set and Take out; every number above.
With the deep built, chests pay much more than they did (a whole large
network is worth about 1,500 credits): watch what that does to the
equipment ladder.

### The deep: networks under the caves

The user, 2026-12-03: "how deep are caves? Are they still pretty shallow.
Could we have deep complex cave networks like minecraft?" They were shallow:
a cave was one chain (mouth, hall, ramp, cavern, and on fewer than half a
second ramp to a crystal room), its lowest floor about 480 units under the
ground, thirteen times the figure's height, with no branches, no loops, and
a dozen of them on the home world. Nothing in the engine set that limit: a
cave is cut with the same bites as digging, into the same fine layer that
follows you about, and a world is 32,000 units to its middle. The generator
was what was small. Built the same day (cave_gen.cpp, `Net`).

**What there is now.** The cave proper is as it was. Under most caves that
have a cavern there is a **network**: rooms on down to a vault, joined
every which way.

- **How big.** Three sizes: small (three in ten: 6 to 9 rooms, floors down
  to 600 to 850 units under the ground), middling (four in ten: 12 to 18
  rooms, to 950 to 1,300), large (three in ten: 22 to 32 rooms, to 1,450 to
  1,900). Never deeper than a fifth of the way to the world's middle, so a
  small moon's stop at about 700. Measured over 30 star systems: six caves
  in ten have a network; a network has 15 rooms as often as not and 33 at
  most; its lowest room is 1,390 units down as often as not and 2,375 at
  most (55 to 65 times the figure's height; Minecraft's surface to bedrock
  is about 65 of its figure's). The home world: 12 caves, 10 with a
  network, 189 rooms.
- **How wide.** Out to 1,500 units past each foot of the mesa, or to short
  of halfway to the next mesa: every cave has its own stretch of ground, so
  two networks never run into each other (and never join: see below).
- **What joins the rooms.**

  | Piece | What it is | Coming back up |
  |---|---|---|
  | Ramp | a slope down 70 to 270 units, two to two and a half times as long as it is deep. Some go up instead | you walk it |
  | Chute | a steep one, 210 to 430 down in about the same distance along | you slide down; the jetpack back up |
  | Tunnel | 200 to 640 units, more or less level, with a dip or a rise every couple of hundred | you walk it |
  | Well | a shaft in a room's floor to a room underneath: 190 to 380 units, and about one in seven is 450 to 800 | the jetpack (it lifts about 215 units from a standing start at first, much more with a jetpack cell); a long one needs a foothold cut in its wall partway |
  | Spur | a low crawl to a small dead end | you walk it |

- **The rooms.** Chambers (240 to 400 wide, four in ten), caverns (400 to
  600 wide and up to 230 high), long low galleries, tall narrow ones, small
  ones, and at most two **great halls** a network (640 to 900 wide, up to
  310 high), never in the top 450 units.
- **It branches and it loops.** Mostly the newest room is carried on from,
  otherwise any room, so there are side branches; about a third of the
  rooms are dead ends. Afterward, rooms that happen to lie side by side or
  one over the other are joined a second way (up to four links for every
  ten rooms).
- **It goes down by stages.** The first rooms keep near the top and only
  the later ones may reach the bottom, so each level spreads sideways
  before the next. It is not one long drop.
- **The vault.** One more room under the lowest, a dead end, up to 340
  units below the rest: lined with crystal and gold like a crystal room,
  with a chest. From 1,300 down that chest is a gold one.
- **Richer the further down.** Gold in the walls is up to 1.7
  times as common at 1,500 units as at 300. Buried ore already ran to
  3,000 units with more gold deeper, so the deep's walls show gold.
- **Dark.** Nothing new: the cave darkness, your lamp, flares, and what
  glows. No map and no trail (the user's call; Minecraft has no cave map
  either: its map item shows only the surface). Flares are the torches.
- **Bats** roost through all of it as they do in a cave: up to six awake
  near you at once. Nothing tougher yet: that is step 2.

**How it is made, in short.** A piece is cut, boxed, and kept only if its
boxes stay clear of every other piece, inside the cave's own stretch of
ground and at least 70 units under the surface; otherwise it is taken back
out and something else is tried. Heights in the network are measured from a
smoothed lower line under the ground, so a room's floor is level where the
ground over it is not.

**Checked** (native tools, 2026-12-03): over 40 star systems, a ball the
size of the figure can get from the hall to every one of 33,869 rooms and
7,027 chests; no piece comes within 20 units of the surface away from a
mesa; no network floods from a sea. The home world went from 8,300 bites to
34,000 and builds in about 36 ms; rebuilding the fine layer round you takes
under 8 ms (both native; a frame deep in a large network costs the same as
one on the surface in the browser). In the browser: opened a gold chest
1,650 down (legendary stone), a rare one, a shallow one; walked and fell
through several levels; fell down a 180-unit well and came back up it and
150 units past its top on one pack (a full pack lifts 484 units in open
air); walked 70 units back up a ramp. The hosted server's code, run on
this machine: a log written under one layout number is gone for a page
with a newer one, pages on the older number are closed, and an older page
is turned away afterwards. The plain local server gives each layout number
a room of its own, also checked. **Not tested:** a real phone, two players online in the game
itself, a whole climb out from a vault by hand. Seen on the way: a figure
left standing in one room 1,420 down was bitten to a blackout by bats in
about 40 seconds, and in another room 1,690 down nothing came for a
minute. They are the same bats as in the caves above; whether that is the
right amount of trouble this far down is for step 2 (the enemies).

**What it changes for stored things.** Chests are kept by their place in a
world's list, and the server's log of a star system names cave formations
the same way, so neither survives a new layout. The page now carries a
layout number (`WORLD_GEN` in shell.html, 2 with this change): opened
chests from an older layout are dropped (stones are kept), and the hosted
server starts a system's log afresh the first time a page with a newer
number connects, and turns away a stale page with an older one. The user,
2026-12-03: "we have had no players yet so online records can be wiped
without issue." **The worker has to be redeployed for the server half of
that.** Saved games hold nothing that the layout changes (digging is not
saved).

**Calls of mine to check in play:** every number above; that most caves get
a network and the rest stay as they were; chutes and long wells that only
the jetpack or digging brings you back from (the user allowed wells; chutes
are the same idea on a slope); that networks keep to their own ground and
never join; that there is no second way out to the surface.

### What glows: finds, deep down

The user, 2026-12-04: "I want to make the glowing stuff in the caves a lot
more rare. e.g. glowing mushrooms and crystals. Maybe you only see it at
depths, come upon a patch of mushrooms or a room that's crystals." Until
then every spot on a cave floor had its own small chance of a crystal or a
glowcap, so they were everywhere, at every depth: the home world had about
600 glowcaps and 800 cave crystals.

Now nothing glows above **400 units** under the ground (eleven times the
figure's height), and below that the glowing things come all together, as
one of two **finds**. Most rooms have neither.

- **A crystal room.** Most of the room's floor, walls and ceiling grown
  over with the world's crystal (up to about 20 clusters). Always: a vault, and a
  cave's geode (however deep it is: most are 300 to 700 down, a few
  nearer 250, and its chest is a crystal room's). Sometimes: a grotto or a spur's end (one in
  four), a room of the network (one in seventy).
- **A patch of glowcaps.** A stretch of floor 60 to 130 units across,
  crowded with caps, the biggest toward its middle (4 to 14 of them). They
  grow back, so a patch is somewhere to come back to. In a cavern below 400
  (one in four), a grotto or a spur's end (one in seven), a room of the
  network (one in seventeen).

Stalactites, stalagmites, columns and gold are as they were. Measured
(native, 39 worlds over five star systems): about 10 crystal rooms and 6
glowcap patches to a world. The home world of seed 1 has 20 crystal rooms
(173 crystals, most of them the vaults) and 9 patches (80 glowcaps).

**It changes the layout:** the cave formations have new places in a world's
list, so `WORLD_GEN` is 3. The hosted server starts each system's log afresh
(digs and modules with it), and opened chests close again.

**Calls of mine to check in play:** the 400; every chance and size above;
that a geode is a crystal room even above 400; that glowcap, which
the first upgrades need, is now only that deep (some traders sell it, and
chests hold some).

**Not built, and worth considering:** tunnels that join one cave's network
to the next mesa's (they are 1,000 to 20,000 units apart on the home
world); a sinkhole or two that opens a network to the surface away from its
mesa; rooms with stepped floors; rock that changes colour the deeper you
go (everything under 150 units is one shade today); the tougher enemies
and the guardian, which belong down here.

Still open, for the later steps: does anything in this game shoot (decision
15 says nothing does); whether a guarded chest stays shut until its guardian
is dead; and whether there are rarer stones above these eight (I had
floated "great stones", one per kind of world behind a guardian, and whether
every player can earn each or there is one holder: with these now named
galaxy stones, that tier needs its own name if it is wanted at all).

In the code: `Planet::chests` and `Planet::caveRooms` (cave_gen.cpp: "The
chests", and `Net` for the deep), and main.cpp's
"Chests and charms" (`namespace Charm`, `chestLoot`, `updateChests`,
`drawChests`). The page: `CHARMS`, `window.setCharms`, `window.charmStore`
in shell.html. Dev hooks: `Module._debugChest(i)` stands you beside chest
`i` (-1 = how many there are), `_debugChestInfo(i)`, `_debugChestTier(i)` (what it can hold, and what it
holds for you now), `_debugOpenChest()`,
`_debugCharm(id, wear)` (id -1 takes them all away), `_debugCaveRoom(i)`
stands you in cave room `i` (-1 = how many), `_debugCaveRoomInfo(i)` (its
depth, cave, kind, whether it is in a network and a dead end);
`GAME_DUMP.chests`, `.charms`, `.nearChest`, `.depth` (yours, under the
ground line), `.caveRooms`.

## Equipment

Everything you can own, and nothing else:

| | Upgrade | Levels | What a level does |
|---|---|---|---|
| **Ship** | Fuel tank | 3 | stock 160; then 1.5x / 2.2x / 3x: the moon comfortably, then the near planets, then anywhere (see *Tuning*) |
| | Cargo bay | 3 | +100 items in the hold and one more cow stall |
| | **Star drive** | 3 | the jump, to any star 3 ly away: enough for the whole home galaxy. II (6 ly) crosses to the nearer companion galaxy, III (12 ly) reaches every star there is. Kept after a jump; each jump burns 40 fuel and a crystal |
| **Suit** | Seals | 3 | air lasts 2x / 3x / 4x |
| | Pack | 3 | carries 40 items stock, then 70 / 100 / 140 |
| | Jetpack cell | 3 | the jetpack's fuel x2, x2.6, x3.1 (the starting tank was cut to 70% on 2026-12-05, the user: "the jet pack starts out over powered. We should make it about half of what it is currently"; 70% is about half the climb, 215 units where it was 430 on the home world; the cells still give what they did) |
| **Tool** | Drill beam (how the beam digs) | 3 | every level overheats: the starter after 1.5 s of digging (5 s to cool), I after 4 s (3.5 s); then +35% / +75% cutting speed, 5 s / 6.5 s before it overheats (2.5 s / 2 s) |
| | Collector (how the beam collects) | 2 | you start with I; II mines **gold** and works 40% faster; III twice as fast |
| | Scanner | unlock | a pulse that shows buried ore nearby for a few seconds |
| | Blade | owned | the other hand tool (Q, or 2): a click is a cut toward the cursor (see *Night*); not upgraded yet |

## The ladder

Where each tier's key material comes from, and what building with it opens.
Any trader builds anything you have the materials for.

| Tier | Key material | Where it is | What it builds | What that opens |
|---|---|---|---|---|
| 0 | ferrite | home, on the ground | **Drill beam I** | the underground, with far fewer stops to cool |
| I | calcite, glowcap, home crystal | home: caves (glowcap only deep down), ground | Seals I, Tank I, Pack I, Jetpack I, Cargo I, drill beam speed | **the moon** |
| – | moon crystal | the moon | **Collector II**, **Scanner** | **gold** |
| II | gold | deep, on any world | Tank II, Seals II, Pack II, Jetpack II, Cargo II | **the near planets** |
| III | far crystals, two kinds | other planets | Tank III, Seals III, Collector III, Pack III, Jetpack III, Cargo III | **the far and hostile worlds** |
| ★ | every kind of crystal in the system, and gold | everywhere | **Star drive** (II and III: more of the same) | **the next system, then further** |

First-pass costs: ten to twenty of the key material and credits rising from
50 (Drill beam I) to about 1,500 (tier III); the star drive is ten of every
crystal kind, thirty gold and 3,000 credits. The trade panel shows each
recipe with have / need counts and, for a material you have never held,
where it is found.

## The item bar

(2026-11-30. The user: "currently the system is a little cluttered and
potentially confusing": a key and a phone button each for flares, the
scanner, breathing and fuel, in one row with the map, the galaxy map, the bag
and the zoom. Then: "Let's try the item bar and see if it makes sense for
this game." A trial: what follows is my design unless it says otherwise.)

**The rule: a new thing to use does not get a new key.** It goes in one of
three places that are already there.

- **In your hands or at your hip: the item bar**, at the foot of the screen
  on foot (between the sticks on a phone). A slot each, under its number.
  *Held* slots are the hand tools, **1 the beam, 2 the blade** (three until
  2026-12-06, when the collector and the drill beam became the one beam):
  one is in hand and the fire button works it. *Quick* slots come after a
  rule: **3 flare, 4 scanner**.
  A quick thing is used at once by its key or a press on its slot, whatever
  is in your hand, so the blade stays out when you throw a flare. A quick
  slot shows how many are left (dim at none) or its recharge, and joins the
  bar once the thing is yours. After another rule, *build* slots: **5 a
  module**, taken in hand like a tool, and the fire button puts one up where
  the pointer shows (see *Modules*). (BarSlot / barUse in main.cpp; BAR in
  shell.html.)
- **In front of you: E.** The trader, the ship, a chest (since 2026-12-03);
  later a door. On
  a phone its button is only there when it would do something, and says
  what: **Trade** (with the trader's name under it) at an open stall,
  **Board** beside the ship, **Out** aboard and landed, **Open** at a chest. Nothing in reach, no
  button. (The user, 2026-11-30: "The use button really doesn't have to be
  there unless it's doing something. E.g you walk in front of a store or
  something.") A stall shut for the night has no button, only the line
  saying it is shut. On a keyboard the "E Trade with …" hint is as it was;
  there is no hint for boarding there (my call: not asked for).
- **Everything else: the bag** (Tab).

**The bag is tabs, and what you pick is spelled out on the right.** *Added
2026-12-05* (the user: "when looking at the inventory the item descriptions
change the size of the modal. We should maybe have that off to the right. We
can also have the ship storage and the suit storage on different tabs."):
**Suit** (the pack, and the galaxy stones under it), **Ship** (the hold and
the cows), and **Module** (this world's store, there once you have a module
on it). Each tab says how full it is. The picked thing is described in a
column of its own on the right, with its buttons (Store in hold, Take, Drop
all...) along its foot; the panel is the same size whatever it says, and a
long description scrolls on a small screen. My calls, unconfirmed: the
stones sit on the Suit tab (they are set in the suit) rather than a tab of
their own; it opens on Suit, or on Module when you open it inside a module
of yours; a click picks a thing and the mouse going over one only shows it
until it leaves the grid, so on the way to the buttons the column goes back
to what was clicked.

**Carbon goes in at the meter it fills.** With carbon to spare, the AIR bar
(on foot) and the FUEL gauge (aboard) become buttons, marked *Air* and
*Make fuel*. A press on the air bar makes air of five carbon (a quarter of
the bar; it was the SUIT bar, *Breathe*, until 2026-12-04). The fuel gauge pours for as long as it is held (decision 10). F
is the same thing on a keyboard.

**Everything you carry is one table** (src/core/items.h, and ITEMS in
shell.html). *Materials* are what you gather: they take room, go in the hold
when you board, are what traders buy, and are what a crash costs. *Kit* is
what you use: it is on the bar, takes no room, has its own limit, stays on
you and is not lost with the pack. Flares are the first kit, and now show in
the bag. A new item is a row in the table.

**A phone's top row is three pills at most:** Map and Bag, with Warp in
flight. (Four since 2026-12-07: Auto, the autopilot, joins Warp in flight.) Flare, Scan, Breathe and Fuel went to the bar and the meters; the
zoom buttons went (two fingers pinch); the Tool button went (the bar picks
the tool); Use comes and goes (above). The galaxy is a tab of the map
(*The maps: one menu, three tabs*); until 2026-12-04 a Galaxy pill joined
the row while the system map was up.

Calls of mine, unconfirmed: quick things fire on a press and are not
selected first; fixed numbers (4 is always the flare, so the scanner alone
shows as 5); G and C still work but are no longer shown; the bar is hidden
over the system map; fuel comes out of the hold before the pack; a tap of F
aboard is one piece of carbon; kit is kept through a crash or a blackout
(flares always were).

Not built, on purpose: a **Make list** in the bag (recipes learned from
traders, made in the field). It waits for a second thing to make, such as
shelters: a crafting screen for flares alone is not worth it, and flares are
bought. Choosing what rides on the bar waits until there are more things
than slots. Decision 3 stands.

## Building with cement

(2026-12-08. The user: "figure out a way to build stuff. Could we make
structures with dirt just like how we're cutting through the terrain?" What
follows is my design; none of it confirmed yet. The section was called
*Building with dirt* until the slot was renamed Cement on 2026-12-09.)

**Dirt is what the beam digs.** Every bite the beam takes out of the ground
gives a load of dirt, up to **100** carried. The first load puts **Cement**
(called Dirt for its first day; the code still says dirt) on
the item bar, **slot 6**, a build slot after the module (it was put last so
1 to 5 kept their keys). Collecting (plants, rock, ore) gives none: only
digging does.

**Cement in hand, the fire button builds.** A ring shows where the next ball of
dirt would go, grey where it can, red where it cannot; held, it sprays like a
cement gun (the user, 2026-12-08: "Can we make it spray our like a cement
gun?"): a glob of wet cement every 0.07 s, a load each, flies from the nozzle
at 380 a second with a spit of spray behind it and sets as a ball where the
ring said, with a splat of grey grit. It flies over cement already built (a
glob that stuck on the first cement it met made a heap grow back toward the
sprayer, and a wall would not climb after the pointer), and the ground stops
it: it sets where it hits, so you cannot spray through rock. A glob that may
not set where it lands (on you, by then) gives its load back. A ball is **12** across its radius (a
beam bite is 20 but only 3 deep, so digging out a ball's worth takes several
bites: a load a bite is generous on purpose, for now). It goes:
- into open space within the beam's reach (120), as far that way as the
  beam reaches if you point further;
- **against ground or dirt already there**, so things are built up from the
  ground and out from what you have built (bridges, arches, overhangs are
  all fine), but never hung in the empty air;
- pointed just *into* ground or dirt, onto its surface there (pushed out the
  nearest way, or straight up where the nearest way is back toward you), so
  a held button keeps a wall or a heap growing under the pointer as it
  moves, and growing up, not at you; deeper in, nothing. (A first try put it on the face
  nearest you, along the line from you, and a heap crept back at the builder
  three balls at a time.)
- never into yourself, within 90 of the ship, on a trading post's paving
  (the same rules the beam has, and a note says which), or inside a module
  (over one, against one and across its doorway from outside are all fine).

On a phone the aim stick points it: the ring goes to the first ground that
way, but never nearer than 40, for the same reason.

**What is built is ground like any other.** You stand on it and walk into
it; the beam digs it away again (and gets the dirt back), and a way cut
through it is clear to go through (it was not at first: see notes.md); water stays out of
it, and a dirt dam stops water flooding further down a dug tunnel; what grew
where a ball lands is buried, as a bite uproots it. It sets like cement: one
pale grey on every world (brown at first; the user, the same day: "maybe we
should make it like cement color. I looks kind of gross if we leave it
brown"), softly mottled, lit by the hour, the top edge catching the sky and
the rest of the edge a shade darker, so what was built never passes for the
ground. Crawlers and bats collide with it as you do (a wall keeps a crawler
out), and cows climb onto it. It stands in front of the plants,
huts and trees behind the walking line (its own run of the body shader after
those). Online, every ball goes to the others as a FILL op, kept with the
digs, so it is there for whoever comes later; offline it lasts while you are
in the system, as digs do.

### Sealed in

(2026-12-09. The user had asked "Does it work to create a shelter on a toxic
planet?"; of the ideas I gave, they said "Yeah, let's do it" to this one and
the next. The numbers and the wording are mine, not confirmed.)

**A space shut all round by rock or cement holds your air.** While you stand
in one the air bar does not drain, whatever the trouble outside is: heat,
cold, toxic air or none at all. It only holds. It does not fill: that still
takes carbon (F), the ship, a trader or a module, so a module stays the
better home and this is the bivouac: air running low, cut a notch, spray it
shut behind you, and wait out the desert noon or the ice night, or make air
from the carbon you carry without the bar running down as you do. With the
bar empty and the space shut, the hits for having no air stop too. (That it
holds on an airless world as well is the simple rule, not the likely one:
one rule to learn. Easy to change.)

- **What counts as shut.** The open space you stand in has no way out within
  **200** of you. A crack about two units wide or less holds: the balls are
  lumpy, and a seal nobody can find the hole in is no fun. Water is open
  space: a way out under a lake is a way out. A big natural cave is not a
  pocket, however far down.
- **How you know.** The air row reads **Sealed in · air holds** (just
  *Sealed in* where the air was fine anyway); the first time, a card says
  what it means; after that a line says *Sealed in* and, on a world that
  drains the bar, *The seal is open: your air is draining again* when it
  comes open. And the space shows as a room: side on, a shut hut is an arch
  with the trees showing through it, so where it stands above the ground it
  gets a back wall of cement in shadow, which fades in as the last gap goes
  and out when one opens. (In the ground a dug space has its dark back
  already.)
- **Finding the gap.** With cement in hand in a space that is shut but for
  one small way out (its walls less than 10 from the middle of it), a blue
  ring pulses at the gap, and the first time a line says what it is. Shut
  that one and it marks the next.

The check runs five times a second on foot (two looks have to agree before
the answer changes, so it does not flicker); it costs a quarter of a
millisecond at worst.

### Cement over a module

What comes out at night cannot claw through cement. A crawler that lands on
cement over your module (4 thick or more between it and the plating) only
scrabbles at it, and a line says so the first time. Thick cement kept them
off before this, since they could not get near enough to tear; now a thin
coat counts too and the game says it. It has to cover where they land: the
roof and both ends, doorways and all, so you spray yourself in at dusk and
cut your way out in the morning. A bare stretch of plating is still torn.
Measured: a bare module on the surface was torn down by three crawlers in 36
seconds; the same module under cement took nothing in a minute.

Not yet: the ship lands through built cement (it still lands on the natural
ground), and it never falls however little holds it up. Cement is not in the
bag or the trade. A cement plug down a dug hole draws pale, half seen
through the ground in front of it.

## Modules: a place of your own

(They were *rooms* for their first few hours. The user, 2026-11-30: "We
should call them modules and we can create different modules in the future.
e.g. a bio module for growing plants". So: a **module** is the thing you
build, and this first one is the plain kind, a place to live. The code still
says room. The user's words below are as they were said.)

(2026-11-30. The user: "I think shelters are a cool idea. Maybe like boxes.
Boxes that you can put in the ground or build up from the ground. That
create the possibility for a nest like thing? ... It would be cool to
inhabit a planet with your boxes ... I feel like the game is missing some
kind of sense of ownership. In minecraft/animal crossing you build a
house." Then, of what I proposed: "Let's go with a strangers nest can save
you. Build a room should probably be expensive so we don't get too much
clutter. Let's make the feature and I'll experiment with it." And: "maybe
it can get destroyed on land by night monsters to encourage burrowing." An
experiment: the rules marked theirs are theirs; the rest is my first pass.)

Until now the only thing in the world that was yours was a name on the
map. A module is a place that is.

- **A module is a box**, about three figures wide and two high, with a
  floor, a roof and a doorway at each end, trimmed in your colour, with your
  name over it. **From outside it is shut to the eye** (theirs, 2026-12-01:
  "the room should be hidden when you're outside of it"): plating, and a
  porthole with the lamp behind it, brighter after dark. Step in and it
  opens as a cross-section like the caves, and with it every module joined
  to it: the nest you are in is open, every other is a closed hull, and
  whoever is inside one you are not in is hidden. Inside: a lamp and a
  crate (your store). (There was a cot; the user: "lose the bed for now.
  You can't really use it at this point".)
- **You put it up from the item bar** (5, once you have one: a *build*
  slot). In hand, the pointer shows where it would go, green if it may, and
  a click builds it. Aimed at open air it is set down on what is under the
  aim, its floor level with the highest ground beneath it (on a slope the
  downhill end stands clear). Aimed at or near a module of yours it goes
  against that one: beside it (their doorways meet and you walk through),
  on top of it, under it. That is the nest.
- **A module does not dig for itself** (theirs: "You should have to dig out
  the space for a structure underground"; my first version cut its own
  space). It goes only where nearly all of its inside (82%) is already
  open: under the ground you drill out a chamber first, and the outline
  stays red, saying how much is clear, until you have. The scraps left in
  the corners are trimmed when it goes in, or they would be lumps of rock
  inside the module. A module in a chamber off a tunnel you dug is a burrow.
- **One module on another has a ladder and a trapdoor between them**
  (theirs: "you should be able to climb to lower modules"). W, or the stick
  pushed up, climbs the ladder and on up through the trapdoor; S, or the
  stick pulled down, climbs down through it; let go part-way and you hold
  on; step off sideways, or use the jetpack, and you let go. The trapdoor is
  floor to stand on and walk across otherwise. (The jetpack takes you
  through as well.) Twice the user was stuck here: first in a stack with
  solid floors ("My jet pack seems broken"), then wedged in the trapdoor of
  a stack in the ground, where a skin of rock was left between the two
  modules. The way through is now cleared when one is put on another.
- **A stranger's nest can save you** (theirs). Whoever stands in a module,
  its owner or not, has their air refilled and their hits healed, and cannot be bitten.
- **Only its owner changes it.** E inside your own module opens its **store**:
  materials kept on that world, out of reach of a crash or a blackout, 60
  for each module you have there, one store a world, opened from any of your
  modules on it. The same panel packs the module up again to carry elsewhere.
- **On the surface the night tears it down** (theirs). Crawlers cannot get
  in (to them the doorways are wall), but while you shelter in a module of
  yours that stands on the surface, each pounce that lands on it tears at
  it: about sixty and it is gone, a minute or so of a night's crawlers
  unless you go out and cut them down. It mends in under a minute when left
  alone. **A module whose roof is under the ground cannot be touched**, and
  neither can one under cement where they land (see *Cement over a
  module*). So the surface is for the day and for show, and the ground is
  home. What you
  stored is never lost: it opens from your next module on that world.
- **Dear on purpose** (theirs: "expensive so we don't get too much
  clutter"). Any trader makes one for 600 credits, 20 ferrite and 10
  calcite, once Drill beam I is built; you carry three at most.
- **Shared like the tunnels.** Online, everyone in the system sees a module
  the moment it is built, and it stays in the server's record of the
  system. Your own modules are in your save as well.

Not allowed: within 170 units of a trading post's paving, within 150 of
your parked ship, overlapping any module, or with a wall through where you
stand. For trying them out, the debug panel (`?debug`) has *+3 modules*.

**Never stuck.** (The user was stuck three times in the first evening,
each time in the spaces round modules: sealed in a stack with solid floors,
wedged in a trapdoor with rock left in it, and "I stood on top of my module
and then walk right to the edge of it but then got stuck in the ground on
my roof".) Two rules stand under everything else:

- **A module's roof and floor hold you up, whatever presses down on you.**
  They are thin, and where rock hangs low over a roof (a chamber dug not
  much taller than the module) the rock pushed the figure's head down and
  its feet through the roof, so it ended astride it. Now the feet are set
  back on top; the head may be in the rock for the moment, but you are on
  your feet and can walk back out. (keepOnFloors.) A side effect: a doorway
  raised up to 22 units above the ground can be walked into.
- **Wedged is never for long.** If the figure is trying to move and has got
  nowhere for a second, and is not simply standing against a wall (it is
  off its feet, or pressed between a floor and something over its head), it
  is set down at the nearest spot where the whole of it is clear and it
  would stand: "You were wedged: pulled free". (pullFree.)

**You can always see yourself in one.** In a module whose floor is under
the ground line by anything at all, the front of the ground thins as it
does down a hole, so you and the module's foot show. (For a few hours a
module that was not wholly buried counted as the surface, and whoever was
in one that stood half in the ground was hidden behind it: the user, "I
can't see myself in my underground module".) The "it is dark down here"
line is not said in a module: its lamp is on.

Calls of mine, unconfirmed: the size; the cost and the three carried; the
82% and the trimming; both never-stuck rules; that stepping into one module
opens the whole nest and not only that module; what the closed face looks
like; the trapdoor (where it is, and how it opens); that a
module can be packed up again at all (a misplaced one would otherwise be 600
credits gone); one store a world, not one a module; the sixty pounces and the
mending; that only your own crawlers, while you are in it, damage your
module (so a stranger sheltering there cannot get it torn down, and it is
safe while you are away); that the ship does not land on or collide with
modules; a "Your module" readout on the HUD (since 2026-12-02 a tag at the
edge of the screen, only while the module is off it).

Known limits of this first version: that only the owner may take a module
down is each player's game's rule, not the server's (as with digging,
nothing checks it). A module packed up while playing alone comes back when
you next go online. Modules do not fall: take one from under another and the
upper one stays where it is. Nothing fades: an abandoned module stands for
good.

Next, if the experiment holds (none of it built): other kinds of module
(theirs: "a bio module for growing plants", which could grow carbon where
nothing grows; mine: a workbench for the Make list, a stall a local moves
into); waking in your
module after a blackout; modules other players can be let into the store of;
abandoned modules fading.

## What the hand tools are called

(2026-11-30, and 2026-12-06.) There are two: the **beam** and the
**blade**. The blade is for what attacks you.

**The beam takes things and digs.** Until 2026-12-06 that was two tools,
the **collector** (plants, rocks, crystals, ore) and the **drill beam**
(tunnels and shafts), on 1 and 2 with the blade on 3. The user: "Let's
combine the collector and the drill so both functions are done by that."
Now what the pointer is on says which it does:

- **Something to collect** (a plant, a rock, a crystal, something growing
  in a cave, ore showing in the rock): the brackets are round it, and
  holding the button takes it. The beam is orange.
- **Bare ground**: no brackets, and holding the button digs. The beam is
  teal. Ore it comes to on the way it takes out, a piece at a time, and
  then it digs on.
- **A press that starts on something to collect only collects**, until you
  let go: the ground under a plant is not dug out the moment the plant is
  gone. A press that starts on the ground digs, and takes whatever it comes
  to.
- **Digging is what heats it** (decision 11). Overheated, it will not dig
  until it has cooled, but it still collects.
- **Ore it cannot take it burns**, as the drill beam did (the user,
  2026-11-19: "we should make it so the minerals turn red and can be
  destroyed by the cutting laser but it takes longer. So people can destroy
  gold if they really want to instead of mining it."). That is gold before
  Collector II, and anything once the pack is full. It digs up to the
  clump, rests on it for 1.2 s while a line says what it is about to do,
  then heats it red and burns it away in three times the time collecting it
  would take. Let go and it cools. A clump that fills your pack part-way
  through is left alone for the rest of that press.
- **On a phone** the right stick aims it: the nearest thing to collect that
  way, or with nothing there, a dig that way.

The traders' two upgrades keep their names and are its two halves:
**Drill beam** I to III (it digs longer before it overheats, cools faster,
bites faster) and **Collector** II and III (it takes gold, and collects
faster). The slot on the item bar is tagged with the Drill beam level.

Mine, unconfirmed: the name "beam"; a press that starts on something only
collecting; collecting while overheated; burning only what it cannot take,
the 1.2 s before that starts, and sparing the clump that filled the pack;
the blade moving to 2 and the flare, scanner and module to 3, 4 and 5;
keeping two upgrades rather than making them one.

The names before that (2026-11-30): they were the mining laser, the
terrain cutter and the light sword. The user: "I feel like the Terrain
Cutter and Mining Laser are easy to mix up on purpose", then "Let's go with
collector and drill beam." The game told you to *cut* plants with the
*mining* laser while the *cutter* was the one that mined into rock. So the
words go with the names too: the beam gathers or takes, and it digs. The
code still says laser (its collecting), cutter (its digging) and sword.

## The shop grows with you

(2026-11-30. The user: "the initial amount of items in the shop is a little
overwhelming. We should keep it simple and add more items as they hit
different milestones." A new player's first post offered nine things to
build, eight of them from materials they had never seen.)

A trader offers only what the next stretch of the ladder is about, and each
step up puts the next few things on the shelf:

| When | The traders add |
|---|---|
| while your ship is broken (a new game) | nothing but Ship repair (since 2026-12-08 with no line under it) |
| to begin with | Drill beam (the beam digs longer) |
| Drill beam I built (the caves are open) | seals, pack, jetpack cell; flares; modules |
| Seals I built (the moon is in reach) | fuel tank, cargo bay |
| landed on the moon, or holding its crystal | Collector (the beam takes gold), scanner |
| Collector II, or gold, or another planet | the star drive |

Under the tiles a line says what brings more ("The traders build more once
you have Drill beam I"), so the shop never looks finished when it is not. What
has just arrived is tagged NEW until the panel is closed. Whatever you
already own some of is always offered, and the two goods a post sells are
there from the start. (shopStage / offered in main.cpp; the stages and what
goes in each are my call.)

## What every resource is for

Nothing in the pack should be junk.

| Resource | From | Used for | Sells for |
|---|---|---|---|
| Carbon | plants, most from trees | **air in the field** (5 carbon = a quarter of the bar); flares | almost nothing; a lot where nothing grows |
| Ferrite | rocks, shallow ore | the drill beam, and some in most recipes; flares; modules (20) | little |
| Calcite, glowcap | caves | tier I; glowcap for the scanner; calcite for modules (10) | modest |
| Home crystal | home world | tier I | little at home, about 3x on other worlds |
| Moon crystal | barren worlds | Collector II, scanner, tier II | the same pattern |
| Far crystals | other planets | tier III, the star drive | **the money**: carried between kinds of world |
| Gold | deep rock, cave veins (Collector II) | tier II, the star drive | a lot, everywhere |
| Cows | home world (the herd grows back) | — | first money; nearly double off-world |

Credits come mostly from carrying crystals between worlds, so the trading
that exists stays as it is: materials prove you have **been** somewhere,
credits prove you have **worked**. Every upgrade costs both.

## The first ten minutes

The objective line walks a new player up the first rungs, one at a time.
Since 2026-12-07 a new game starts with the ship down and broken, and the
first rungs are mending it (*The ship comes down broken*, below): gather
10 carbon, sell it, dig 5 ferrite for the hull (the trader gives you the
blade), bring 5 calcite from a cave for the engine, then lift off and land
again. After that the list goes on from step 11. The list as it was, still
what a save that never crashed follows:

1. Land. → 2. Press E to step out. → 3. Hold the mouse button on a plant
(n of 10 carbon). → 4. Go back to the ship and board it. → 5. Parked,
it makes fuel from the carbon (F held, until 2026-12-07). → 6. Walk to the trading post (its trader talks you through it
the first time). → 7. Sell something. → 8. Take 5 ferrite from rocks,
and build Drill beam I (25 credits). → 9. Dig with it: hold the mouse
button on the ground. → 10. Bring back calcite from a cave, with the
waypoint at the cave's mouth; in the dark inside, press 2 for the blade.
→ 11. Get Seals I. → 12. Land on the moon. → 13. Bring back moon crystal.
→ 14. Mine gold. → 15. Reach another planet. → 16. Collect every kind of
crystal (n of N). → 17. Build the star drive. → 18. Jump.

**One action a step, with the way shown and a clip of how** (2026-12-05).
The user: "We need a more simplified tutorial. Select the harvester tool
and harvest some carbon - This will show a mini video snippet so they
understand. When you go to the village let the villagers talk to you and
explain everything on your first time." And: "Way points. For the tutorial
we need way points. E.g. havest carbon shows you where you need to go on
the map. also, when you need to collect mushrooms it show you where they
are in the cave. When a new player comes they can get waypoints from the
trading post until they're up to speed."

- **One thing to do per line**, in a few words: "Press E to step out of the
  ship", "Hold the mouse button on a plant to gather it (3 of 10 carbon)".
  With the blade in hand the line first says "Press 1 to take the
  beam".
- **A clip under the line** for the steps that are a skill: gathering
  (the beam taken with 1, the cursor held on a tree until it comes
  apart and its carbon flies over), making fuel (F held, the gauge
  filling), and digging (added 2026-12-05, the user: "once we buy the drill
  beam 1 it should show us a little tutorial on how to use it": the beam
  held on the bare ground in front, then under the feet, and
  the figure drops down the shaft it has dug). The dig step is done after
  a couple of seconds' digging with Drill beam I. A few seconds each, looping, recorded from the game itself
  (`trailers/tutorial_clips.mjs` into `assets/tutorial/`; record them again
  when what they show changes). Not on a phone: they show a mouse and keys.
- **Waypoints** (*Waypoints*, below) for the first jobs: the nearest plant
  while you gather, the ship to make fuel, the post to sell at, rocks for
  the ferrite, and calcite in a cave (the user, 2026-12-05: "when it told
  us to get calcite from the cave, it should give us a way point. That's a
  cool way to introduce caves to the user"): first the cave's mouth
  ("Cave: Calcite inside"), then, once you are in the cave, the nearest
  formation.
- **The blade in the dark** (added 2026-12-05, the user: "after you enter
  the cave to get calcite and recover it. It tells you that it's dark in
  there. Pull out your blade to light the way and defend against
  enemies."). In a cave's rooms on the calcite step (not down a hole of
  your own), the line says "It's dark in here. Press 2 to pull out your
  blade: it lights the way and fends off enemies", over a clip of the
  blade's light opening up in a dark cave and following where it points.
  Drawn there once, the step is done for good. Then, at the calcite with
  the blade still out and nothing after you for a few seconds, "Press 1
  for the beam, and hold the mouse button on the calcite".
- **The trader talks to you the first time.** Coming up to an open stall
  for the first time, its trader calls you over in the small chat every
  visit starts with (decision 3): who they are, that they shut at dusk, and
  the choices. Each tab is explained the first time you open it, as the
  trader's line beside it: Sell (and that carbon is to keep), Buy,
  Upgrades (and Show me where). A line about your ship's mending takes its
  place once the mending moves on. The call comes once per game, till you
  pick a choice (a save that has already sold somewhere has had it). Until
  2026-12-08 it was a tour of the whole panel, a page a tab; the user: "In
  the tutorial phase it still opens the panel right away when you walk near
  the trading post".
- **Their words type out** (the user, 2026-12-05: "When the aliens talk
  to you in the shop their text should type out like animal crossing or
  somethign."). Every trader's line, the welcome's pages included, appears
  a letter at a time, with the mouth on the portrait moving while it does
  and a stop at the end of each sentence. A click on the bubble, or on
  Next, shows the rest at once; Next again goes on. My calls, unconfirmed:
  the speed (24 ms a letter, about 40 a second), the stops (0.26 s at a
  sentence's end, 0.12 s at a comma), no sound (the game has none yet), the
  bubble at its full size from the start, and the words shown at once for
  players who ask for reduced motion.
- **The trader stands to the left of the panel** (the user, 2026-12-08:
  "Make the alien talking at the store a different. The menu changes sizes
  when they talk. Maybe the alient can be on the right side or left or
  something so there's room for the texts."). A column down the left holds
  a big portrait, the name, and the speech bubble under it, with the tabs
  beside it; the panel keeps one size and one place whatever is said, and
  a long speech scrolls in the bubble. My calls, unconfirmed: the left
  side, the panel 1090 wide (it was 840), the credits and room moved to the
  end of the tab row, and on short screens the panel always the full
  height so changing tabs does not resize it either.

My calls, unconfirmed: which steps have a clip (gathering and fuel only),
no clips on a phone, the trader's words, the welcome opening by itself as
you come up to the stall rather than waiting for E, the automatic
waypoints ending after the calcite (from there a trader marks the way on
request), the ferrite step added before Drill beam I, and how much digging
ends the dig step. For the blade step: what counts as in the cave (under
the ground and in or near one of its rooms), the step skipped if the blade
is already out as you come in, the beam line at the calcite, and the
flare tip held back until the blade step is done.

### The ship comes down broken

(2026-12-07. The user: "Let's change the tutorial so your ship is broken.
... mainly you drop in on the planet and it shows you how to harvest
carbon, then you go sell it, and then they tell you how to dig and you go
get some ferrite, and then they gift you the sword and you go use it in the
cave to get calcite. They then use the calcite to fix your ship.")

- **The fall.** Play, and the ship comes down on its own: from high over
  the world and off to one side, trailing smoke and sparks, rocking, in
  three seconds; it hits beside the trading post (within 520 of it, where
  the hold can still be sold from), tips over at 18 degrees, throws up
  earth, smoke and embers, and the screen shakes. A banner: "Crash landing.
  Your ship came down hard by a trading post. It won't fly again until it
  is mended." No first landing to fly.
- **Broken.** Smoke rises from the crack and the engine, with now and then
  a spurt of sparks. W does nothing but cough smoke ("It won't lift off:
  the hull is split and the engine is dead. The trader at the post can mend
  it"). The HUD says BROKEN, "SHIP DOWN". You start without the blade; the
  beam is all you have. A broken ship is still somewhere to shelter: at
  night the line says "It is dark out here, and the crawlers are coming
  out. Your ship keeps you safe".
- **The task line.** "Press E to step out of the ship" → "Press A or D to
  walk" → "Press W to jump" → "Hold Space to fly with your jetpack" (see
  *First steps*, below) → "Hold the mouse
  button on a plant to gather it (n of 10 carbon)" → "Take your carbon to
  the trading post and sell it" (the trader's welcome, told the ship came
  down smoking) → "Dig down to ferrite: hold the mouse button on bare
  ground. Let the beam cool when it steams (n of 5 ferrite)", with the dig
  clip and a waypoint at the nearest buried ferrite ("Ferrite: dig down",
  a shallow clump before a deep one) → "Take the ferrite to the trader to
  mend your hull" → on Upgrades, **Mend the hull**, Mend → the hull is
  patched and the trader gives you **the blade** for the dark and the bats
  → "Bring calcite from a cave ... (n of 5)", with the cave waypoint and the
  blade-in-the-dark step → "Take the calcite to the trader to mend your
  engine" → Mend → "Your ship is mended", the tank filled → "Your ship
  flies again: go back and press E to board it" → "Hold W to lift off" →
  "Now land again". Then the moon, as before.
- **The shop** offers nothing but Ship repair while the ship is broken
  (*The shop grows with you*). Ship repair is a tile like any upgrade, in
  two steps: hull (5 ferrite) then engine (5 calcite), no credits. Its tile
  and details say only **Mend the hull** (or the engine), how much is still
  wanted, the material with have/need, Show me where and Mend: the trader
  beside it says the rest (the user, 2026-12-08: "for the ship repair.
  There's still a lot of words. Do we need all that?"). Gone from it: what
  mending does, what it is now, where the material is found, "Missing the
  materials in red", and the line about the traders building more.
- **The blade, given** (added 2026-12-07, the user: "When it give you the
  blade I want it to be like breath of the wild style where it's really
  clear you get the item."). Mending the hull, the trader holds the blade
  out: a glowing **Take the blade** under their words (shutting the panel
  any other way does the same). Then the moment is held: the screen dims at
  the edges and the HUD, bar and pad go; your figure lifts the lit blade
  straight up over its head, the camera comes in close, light comes off it;
  above, the blade drawn large rises into a slowly turning burst of rays, in
  your own colour (the blade is); below, a box: YOU GOT / **the Blade** /
  from (the trader) / what it does / "Press 2 to draw it, and click to
  cut". Nothing moves you meanwhile. After 1.4 s, E, a click or a tap goes
  on (the E does not go on to open the stall again). No sound: the game has
  none. My calls, unconfirmed: the button to take it, the look and words,
  the 1.4 s, the camera 1.7 times closer, and only the blade getting this
  (`beginGift` / `updateGift` in main.cpp, `#itemget` / `window.itemGet` in
  shell.html; `GAME_DUMP.gift`).
- **The ferrite is near the top** (added 2026-12-07, the user asked "why
  is the ferrite so deep?", then: "maybe just make ferrite more common on
  the surface level only and then keep it pretty much the same
  underneath"). Ferrite was as likely 300 down as 50 down, so most of it
  was deep, and in a poor stretch the nearest shallow clump could be 760
  away. Now the top of the ground, on every world, holds more ferrite,
  24–70 under the surface; below that, nothing changed. From the post on
  seed 1 the waypoint's ferrite went from 740 away to 46. See
  docs/architecture/world.md, *Buried ore*. `WORLD_GEN` is 4: the hosted
  server starts each system's log afresh. My numbers, unconfirmed.
- **Who gets it.** A new game only. A save from before it has no
  `broken` field, reads 0 and flies as it did; there was no version bump.

My calls, all unconfirmed: ferrite mends the hull and the blade comes with
that mend (the user said "they gift you the sword" after the ferrite; I made
the gift part of the hull repair rather than a separate step); 5 ferrite and
5 calcite; the crash happens on its own, with no landing first; the tank
filled on the engine mend (so the make-fuel step is skipped unless the tank
runs low later); no credits for the repair; the shop held back while broken;
the old-save rule above. In code: `App::broken` (2 hull and engine, 1
engine, 0 flies), `F_MENDED`, `beginCrash` / `crashImpact` /
`updateBrokenShip` / `mendShip` / `mendTalk` in main.cpp; `REPAIR` (99) and
`mendLine` in shell.html. Test hooks: `?notitle&wreck` starts broken without
the title, `Module._debugBroken(n)` sets it, `GAME_DUMP.broken` and
`GAME_DUMP.crashT` (the fall's clock, -1 when down).

### Where the task line is

(2026-12-07. The user: "The tutorial instruction are a little hidden. Maybe
the should appear in the middle of the screen or up top.") The task line is
no longer a row at the top of the HUD panel but a card of its own at the top
middle of the screen: NEXT over the step in large type, the step's clip
under it, glowing like a waypoint's tag. A new step slides in and glows
three times (a count going up, "3 of 10 carbon", does not). After 15 s it
sits back, smaller and calmer, but stays up. Event banners ("Crash
landing") come up under it. Hidden while a map is open. On a phone it is
one smaller line between the HUD and the Map and Bag buttons, and the
steps speak of the sticks from the start (they used to say keys until a
thumb touched a stick). My calls, unconfirmed: top middle rather than the
middle of the screen (the middle is where the ship, the figure and the
LANDED message are), the look, the glow, and still going quiet after 15 s.
(`#topstack`, `#hud-obj` in shell.html.)

### First steps

(2026-12-07. The user: "We should remove the on foot pop up. It's way to
much information. Maybe we can add tutorials for basic movements before
harvesting.") The card that came up each time you stepped out, with every
key and rule for being on foot, is gone. In its place, before the first
gathering, the task line teaches getting about, one thing at a time, each
done as soon as you do it: "Press A or D to walk" (a second's walking on
the ground), "Press W to jump" (one jump), "Hold Space to fly with your
jetpack" (half a second on it). On a phone: "Push the left stick left or
right to walk", "Flick the left stick up to jump", "Jump, and keep the left
stick up to fly with your jetpack". Both openings get them, broken ship or
not. Anything else the card said is in the key menu (H) and the help.
My calls, unconfirmed: these three and no more (sliding, swimming, the bag,
health and air are left to the key menu and to when they come up), how much
of each counts. Each has a clip under the line (added 2026-12-07, the user:
"can we add videos for those as well?"): walk (D held, then A), jump (W,
twice), jet (Space held, up and back down), close on the figure with the key
cap in the corner; `walk`, `jump`, `jet` in `trailers/tutorial_clips.mjs`. (`moveStep` in objective(),
`F_WALKED`, `F_HOPPED`, `F_JETTED`.)

### Waypoints

One mark at a time: a ring and a light where the thing is, a point coming
down onto it, and a tag. While the mark is on the screen the tag stands
over it ("Carbon 70"); off the screen it sits at the edge the mark is past,
with an arrow ("◂ Your ship 2.9k"), and underground it says so ("Glowcap
2/6 (in a cave) 430"). The world map shows it too, on the ring and in the
close-up. Close enough, the tag goes; the mark stays.

- **What the task line wants** (the first jobs): the nearest plant, your
  ship, the nearest trading post, the nearest rocks.
- **What a trader marks for you.** On the Upgrades tab, under what a
  piece of equipment costs, **Show me where** has a button for each thing
  you are short of. Pressed, the trader marks the nearest of it: a patch of
  glowcaps down in a cave, calcite formations, a gold vein, a world's
  crystal; for a crystal from another world, the mark points at that world
  until you are on it, and then at the nearest there. It counts ("Glowcap
  2/6") and goes by itself once you have what was needed; pressed again, or
  the × on the tag, takes it away. It comes before the task line's own.
- **Into a cave by its mouth.** For something in a cave, the mark is first
  at the mouth of the cave nearest it, and moves onto the thing once you
  are underground and nearer to it than the mouth is (a hole you dug
  somewhere else does not count). **Once you are in a cave** that has some
  of it, the mark goes to the nearest of it in that cave and never back to
  a mouth (the user, 2026-12-05: "Once you go in the cave for the glow caps
  we should turn that way point to the mouth of the cave off. It makes it
  seem like you need to go back to the mouth when you should be focusing on
  the caps inside the cave."). A cave with none of it sends you back out,
  to the mouth of the cave that has it (not straight through the rock to
  it, however near).
- **The tag** is bigger than the other tags and glows, pulsing, faster at
  the edge of the screen (the user, 2026-12-05: "they could be a bit biger
  with some glowing effect to get the players attention"), and is kept
  wholly on the screen however long its words ("make sure the way point
  guide messages that show you the direction of the thing on the sides of
  your screen don't get cut off").
- **Nearest** is as the crow flies from you, and of two near ones the one
  that gives more (a tree over a tuft of grass). It moves on to the next
  one as you take them.

My calls, unconfirmed: one mark at a time; the trader's marks are free and
always offered, not only to new players; a straight line, not a path
through the caves; the mint colour.

**Carbon comes first** (2026-12-04). The user, after watching their son
start a game: "the first task was to sell something at the store but it
should probably to collect carbon. Also, there was no plants in sight
because we were on a snow mountain and we had to boringly walk somewhere."
The line used to send a new player to the post and ask for a sale before
anything had been gathered, and making fuel came after that. Now the first
job on foot is the one everything else runs on: plants are carbon, and
carbon is fuel and air. The user asked for carbon first; the rest is my
call, unconfirmed:

- The job is **10 carbon**, and the line counts it ("3 of 10 carbon"), so
  each plant taken is seen to be a step. It says how: hold the mouse button
  on a plant (on a phone, the right stick).
- **Then fuel, then the post.** With the carbon in hand the line sends you
  back to the ship (to hold F, until 2026-12-07; now boarding is enough), so the ship is fit to fly before you wander
  off, and only then to the post. The walk and the sale now say what to
  bring ("it buys rocks and crystals").
- **If nothing grows in sight**, the waypoint shows the way to the nearest
  plant (it said so in words, "None in sight: the nearest are ◂ 700",
  until the waypoints came, 2026-12-05).
- A ship that a rescue set down counts as landed: a first landing that
  went wrong no longer leaves the line asking you to land while you sit
  parked.

**Where a new player comes down** (the same day, for the second half of
what the user said). It was the post with the highest sun, whatever grew
there, on the levellest ground beside it. One of the first world's five
posts stands in the snow with nothing growing within 13,000 units of it,
and it had the highest sun for about a quarter of every year (27 minutes),
so about one new player in four began there. Now the post is picked for
what the first ten minutes need (`dropPost` in main.cpp; all of it my
call, unconfirmed):

- **Things growing in sight.** A post where less than 20 carbon grows
  within a screen of any place beside it counts a quarter as much.
- **Daylight ahead.** Each post is scored by the minutes its stall will be
  open in the first ten after the ship is down, less three times any wait
  in the dark. Worlds do not spin, so the sun moves round the sky once a
  year, and a post where it is mid-morning has more day left than one at
  noon. Beginning at noon gave about six minutes before the stall shut and
  the dark and the crawlers came; this gives ten where a post allows it.
- Beside the post, the ship comes down where the most grows in sight, and
  of places about as green, one of the levellest.

It still depends only on the world and the hour, so people who arrive
together come down by the same post. On the first world the sweep
(`Module._debugDropSurvey()`, every degree of the sun) never picks the
snowy post now; for about 7% of the year the best there is has under five
good minutes (a stall that shuts four minutes in, or a minute or so of dark
before dawn), because the two green posts either side of the snowy one are
far apart. Playing alone, the world's clock starts at the same hour every
time (noon over the ranch), so a new game alone always begins by the same
post: the ranch's under the old rule, the post just west of it (post 2)
under this one, where the morning is. Online the hour is the server's,
which is how a start by the snowy post came about.

Pacing targets for someone playing for the first time: first fuel made by
minute 3, first sale by minute 5, the drill beam by minute 8, a purchase every three to five minutes
after that, the moon by minute 25, another planet by minute 45, the jump at
ninety minutes to two hours. A second system should take about half that.

## Dying, and going back for it

(The user's board, 2026-12-04, three High items: "When you die you should
drop your stuff but you can go back and pick it up where you died." "When
you die your ship should regenerate you from your genetic code. Maybe it
shows an animation of a double helix and a loading bar type thing." "We
need to make ships blow up when they land at too high of a velocity." Built
the same day; the numbers and the rest below are my calls, unconfirmed.)

- **What you carried lies where you fell.** You die (the last hit): your pack
  drops to the ground under you as a small capsule with a light over it
  and a thin beam up into the sky, so you can find it at night and from the
  air. A crash leaves the pack and the hold beside the wreck the same way.
  Walk up to it (34 units) and what fits in the pack is yours again; the
  ship's tractor beam over it takes it all into the hold. "You have it all
  back" when it is empty. Lost in a star, or adrift out of fuel, it is gone:
  there is nowhere for it to lie.
- **It is yours alone.** Other players do not see it and cannot take it.
  Kept in the browser between visits, one list a star system, at most six
  places (the oldest goes); dying near one (80 units) adds to it. A tag at
  the screen's edge points the way: "◂ What you lost 1.4k".
- **The ship grows you a new body.** After you die, and after a
  rescue from a ship that blew up with you in it: a double helix of light
  winds up beside the ship and a body forms in it, 2.6 seconds, while a
  bar reads REGENERATING FROM YOUR GENETIC CODE over a line of the code
  itself. Your hands are off the controls until it is done. A crash that
  leaves the ship whole is not a death: you were in it, and the rescue sets
  you down as before.
- **A ship that lands too fast blows up.** Faster than 9 units a frame (a
  ship let fall from high in the home world's air lands at about 7, so a
  burn toward the ground is what does it): a flash, a fireball thrown
  through the exhaust's own fire and smoke, burning hull pieces, the screen
  shakes, and a scorched wreck smoulders where it hit. A bigger hit makes a
  bigger blast. Tipped over or on ground too steep at a gentle speed, it is
  wrecked whole as before. Until now a ship could not crash on speed at
  all: the limit (100) was beyond any speed a landing reaches. `blowSpeed`
  in the debug panel (*Ship blows up landing faster than*).
- **Online, the others see it.** A ship blowing up, and its wreck after,
  show on every screen at that world.
- **Sliding shows online too.** (Same board, High: "Multiplayer could not
  see the slide when the other play is hodling shit to slide. It just
  looks like they're moving weird.") A player sliding (Shift) now slides on
  everyone else's screen, in the slide pose, with the dust off the ground.

## The world map

(The user's board, 2026-12-04, High: "We need some kind of world map that
show you what you explored so far. e.g. show the caves where the trading
posts are and how much of the planet is still unexplored to you." Built the
same day; the details are my calls, unconfirmed.)

- **M on a world opens the map on its World tab** (on foot, landed, or
  flying in its air). See *The maps: one menu, three tabs* below.
- **The world as a ring**, turned so you are at the top, its relief drawn
  round it. Ground you have seen is in its own colours, sea blue; ground
  you have not is hatched grey. The night side is shaded. Marks: trading
  posts (always shown: the locals tell you where they are; one you have
  not been to is drawn hollow), cave mouths you have seen, your ship (or
  its wreck), your modules, what you lost, and you. The header says how
  much of the ground you have seen ("You have seen 3% of its ground"), the
  caves found and the posts.
- **A close-up strip** under it: 6,000 units of the ground round you, in
  profile, with the same marks and their names (the trader's, "your ship",
  "cave"). Click the ring to look somewhere else; H brings it back to you.
  Ground you have not seen there says so: "You have not been here yet".
- **What counts as seen** is what has been on your screen while you were
  on foot, landed, or flying low enough to see the ground, in steps of 100
  units of ground. Kept in the browser, one record a star system (each
  player their own). Underground tunnels are not drawn: no cave map (the
  user, 2026-12-03).
- Keys while it is open: H back to you, a click on the ring looks there,
  and the maps' own keys (below).

### The maps: one menu, three tabs

(The user, 2026-12-04: "We should fix the map menu. There's three views and
the could all be tabs on the same menu rather a weird thing." Until then M
went world map → system map → shut, J opened the galaxy, and each had its
own way out: a *System map* button, a *Galaxy map* pill, two close buttons.)

- **One menu, tabs at the top: World 1, System 2, Galaxy 3**, and one close
  button at the top right. A click on a tab or its number switches.
- **M opens it** on the World tab where there is a world under you, else on
  System (out in open space the World tab is greyed out: "land, or come
  down into a world's air"). **J opens it on Galaxy.** **M or Esc shuts
  it** from any tab, and J shuts it from Galaxy.
- **System is still the game itself**, the camera pulled out to every
  orbit, so you can go on flying with it up; only the maps' keys (M, J, Esc,
  1 2 3) are the menu's there, so 1 2 3 do not change the tool. World and
  Galaxy are drawn over the game and take every key while up.
- The phone's Map button opens and shuts it the same way; the Galaxy
  button that came up on the system map is gone (it is the tab).
- My calls, unconfirmed: M always opens on World or System, not on the tab
  last used; numbers for the tabs; the order World, System, Galaxy (small
  to big).

## Where the ideas come from

Borrowed, and what each one is here:

| Idea | From | Here |
|---|---|---|
| A hazard meter that sets how long you can be outside, recharged with common stuff you pick up | No Man's Sky | the suit meter; carbon |
| A drive you must build to reach the next star, so each system is a stop on a journey | No Man's Sky | the star drive and the jump |
| Trading posts; things worth more where they are rare | No Man's Sky | built |
| Being paid for discoveries | No Man's Sky | charting pays credits |
| A scanner that shows what is under the ground | No Man's Sky | the scanner |
| Tool tiers: you can see the good ore before you can mine it | Minecraft | gold, visible from the first tunnel, needs Collector II |
| Deeper is richer | Minecraft | built (gold from about 150 down) |
| You lose what you carried, wake at your bed | Minecraft | decision 7; the last post is the bed |
| Dig in to survive the night | Minecraft | underground is shelter |
| A small inventory and a chest at home | both | the pack and the hold |
| A bar of numbered slots for what is in your hands | Minecraft, Terraria | the item bar |
| Quick keys for what you need mid-fight, without putting the weapon away | Terraria | the bar's quick slots (flare, scanner) |
| A house you build, and a chest in it | Minecraft, Animal Crossing | modules and their store |
| Treasure at the bottom of a cave: things you find instead of buy | Minecraft, Terraria | the caves' chests |
| A few slots for charms that each change how you play, swapped only somewhere safe | Hollow Knight (charms, changed at a bench) | galaxy stones; changed at the ship or in a module |
| What other players build helps you, and nobody can wreck it | Death Stranding | anyone shelters in any module; only its owner changes it |
| The night comes for what you built on the surface | Minecraft, Terraria | crawlers tear down a surface module; a buried one is safe |
| Fuel as a range limit, landing as the risk | Kerbal Space Program | built |

Left behind on purpose: crafting grids and part trees, base building,
placing blocks, hunger, space fights, creature cataloguing, story
missions. (Monsters and combat were on this list until 2026-11-25: see
*Night*.)

## Parked

Good ideas that wait until the loop above is fun. Parked, not dropped:

- **Staying instead of leaving** — settling a world, robots that copy
  themselves and build it up over time. The natural second act: a reason to
  come *back* to a system. (Begun 2026-11-30 with *Modules*: a place of your
  own on a world. The rest is still parked.)
- **Many systems that differ** — after the first jump every system is the
  same ladder with new worlds. Harder stars, rarer kinds of world, things
  only found three jumps out: once one system is worth finishing.
- ~~**Multiplayer.**~~ Built 2026-11-23 (players share a system's world —
  tunnels, mined ore, cut plants, trader stock — and see each other; no
  collisions, no combat, own progress each). Whether players can attack
  each other is undecided. Everyone shares one universe (2026-11-23, the
  user: "everyone uses the same universe by default. They can land on
  different planets/locations though. It makes sense to be within reasonable
  distance to alien bases"): a new game starts in the same first system
  (seed 1) for all, dropping in near one of the home world's trading posts,
  about 400 to 750 units to one side (which post: see *The first ten
  minutes*; it was the one with the highest sun until 2026-12-04). Players
  start apart but always with a trader close by. Where every star is, and
  what is there, is the same for everyone (the galaxy map,
  [universe.md](universe.md)), so whoever jumps to the same star arrives in
  the same system, and names given there are seen by all. Starts stay on the home world (my call, unconfirmed):
  the stock suit and tank are tuned for it. Online is the default (the
  user: "play online should be the default. We can add the other options
  later if we want them"): the title is a name and Play, with no New game
  and no offline choice for now. **Transmissions** (built 2026-11-25; the
  user: "send transmissions to other players. For now it could be a global
  chat for anyone on the server"): Enter opens a box bottom left; a line
  goes to everyone on the server, whatever system they are in, tagged with
  the sender's star when it is not yours. New lines show for twelve seconds
  and fade; opening the box shows the last fifty (a newcomer gets them too).
  Text only, 200 characters, one line every 1.2 s each. No accounts, so
  names can be borrowed, and no word filter yet.
- ~~Salvaging your wreck~~ — done 2026-12-04: what you carried waits by
  the wreck (see *Dying, and going back for it*).
- **Fuel you have to find**, parachutes and heat shields for worlds with
  air, landing gear — more ship equipment, once the suit and tool are right.
- **Things that live on other worlds** — to abduct, to avoid, to sell.

## Keys

Ship: W thrust, A/D turn, Space tractor beam, E step out (parked, the ship makes fuel from
the carbon you carry by itself; F aboard only says so, since 2026-12-07), M map (tabs: 1 world, 2 system, 3 galaxy; M or Esc shuts it), **T warp** (open space only: see *Warp*), **P autopilot** (see *The approach autopilot*), **J galaxy map**
(jump from it with a star drive, clear of every world), **N name** the world
you have charted, **R rescue** (after a crash, adrift with an
empty tank, or parked on too little to lift off). On foot: A/D walk,
W jump, Space jetpack, mouse fires the tool (with the blade out, each click
is a cut), the item bar: **1 the beam** (it takes what you point at, and
digs into bare ground), **2 the blade** (or Q to swap them), **3 flare**,
**4 scan**, **5 a module in hand**, **6 cement in hand** (see *Building
with cement*) (or a press on a slot), **F air from carbon**, E trade / board / open a chest / open your
module's store, W and S on a ladder between modules, Tab the bag (tabs:
Suit with the galaxy stones, Ship, Module). The right mouse button is kept for interacting with things: it opens
a chest in reach. Online: **Enter
transmits** (global chat).

## Tuning: what is measured and what is not

- **The tank wall is soft.** Measured with the lander's own physics (a
  native harness, straight-up burns from the home surface): ~83 fuel to
  climb to the moon's distance, ~89 to escape the home world, ~40 more to
  land in another planet's gravity well, 4-8 for a careful landing. The
  stock tank is 160: the moon with room to spare, not another planet in one
  hop. Fuel is made from carbon at 8 a piece (decision 10), so a full tank is
  20 carbon and the moon trip about 11; the moon grows none, so the way home
  has to be carried there. Coming down from the drop takes ~2.5 with a
  perfect burn (the atmosphere does most of the braking), and 6 or so in a
  headless test of the autopilot; the ship starts with 20.
- **Never played through end to end.** Every step is tested on its own in
  the browser (title, recipes, pack and hold, suit and blackout, gold wall,
  scanner, crash and rescue, warp, jump into a new system with everything
  kept). The pacing targets above (first sale by minute 5, the jump at
  ninety minutes to two hours) have not been checked against a real cold
  start. That is the next job.

## Build order

Each step leaves the game playable. All built 2026-11-23.

1. **Keep what you build.** Save and load; a crash costs cargo and puts you
   at the last post; score becomes credits for charting. Nothing else
   matters while progress can vanish.
2. **Turn the shop into the ladder.** Recipes cost materials; the drill beam is
   bought, not given; recipes show have / need; the objective line.
3. **Pack and hold.** The pack's limit, the hold, trading from the hold
   when parked near a post, dropping things you do not want.
4. **The suit meter.** Drain by kind of world, Seals, carbon top-ups,
   refills at the ship and at posts, heat follows the sun, shelter
   underground.
5. **Tool walls.** Gold needs Collector II; the scanner.
6. **Flight as a wall.** Tune the tank so the stock ship reaches the moon
   and no further; time warp on long coasts (a hop is two minutes of
   nothing today); the herd grows back.
7. **The star drive and the jump.** Generator guarantee (two kinds of far
   crystal), the recipe that lists the system's kinds, a new seed with
   equipment kept.
8. **A front door.** Title screen, then tune everything against the pacing
   targets by playing from a cold start.

What each step became: the save is one JSON object in localStorage (one
JSON array of numbers until 2026-12-05, when it became named fields: see
`saveText`)
(`visitor:save`, `saveText` in main.cpp), written on landing, every trade,
boarding, a crash and a blackout, and it names its own system, so the page
picks the saved seed; the recipes and the ladder are `Trade::recipe` in
trade.cpp, with materials named by role and resolved per system by
`Trade::systemOf`; the generator guarantee is in system_gen.cpp (bare-rock
planets nearest home turned into missing kinds); the jump saves the next
seed and reloads the page into it. (Since 2026-11-28 the seed is the star
you pick on the galaxy map, the drive is kept, and the systems you leave are
remembered: [universe.md](universe.md).) `?notitle` in the URL skips the title
into a fresh game and drops in at the ranch (-90 degrees, by the herd) every
time; the capture rig and the tests use it.

## Open

Decided above and now built; these are the ones most worth a second opinion
after playing, because each changes how the whole game feels:

- **The suit meter** (5). The biggest change: it adds pressure to walking
  around, which is calm today. The home world stays calm either way.
- **Fuel made from carbon** (10). Built 2026-11-27, in place of free fuel on
  every landing: ties mining to flying and makes dead worlds dangerous to
  visit. Worth watching how long the first trip off the home world takes.
- **Trading from the hold only when parked close** (6). Rewards a precise
  landing; punishes a sloppy one with walking — or, since 2026-11-27, with
  40 credits to have the ship brought to the post. Is 40 the right price?
- **Leaving as the goal** (1), rather than building something where you are.
