#pragma once

// Live, in-game-tunable knobs — the C++ twin of cow-abductor's DEBUG object.
// The HTML debug panel (shell.html) owns the UI + localStorage persistence and
// writes into window.DBG; main.cpp's syncDebugFromJS() copies those values into
// this struct each frame, so gameplay code can just read gDebug.* directly.
struct Debug {
    // 0.15 (the original's tuning) gives thrust-to-weight ~1.25 at the home
    // planet's surface (g = density * baseRadius / 8000 ≈ 0.1) — enough to
    // climb to orbit. Below ~0.1 the ship can never leave the ground.
    float thrust = 0.15f;
    // The stock tank. Measured with the lander's own physics (a native
    // harness, straight-up burns from the home surface): ~83 to climb to the
    // moon's distance, ~89 to escape the home world, then ~40 more to land in
    // another planet's gravity well. 160 is about 1.7x an ideal moon trip —
    // the moon with room to spare, not another planet in one hop. (Nothing
    // refills it for free: fuel is made from carbon, see startFuel.)
    // The fuel-tank upgrades multiply it (Trade::fuelScale). It was 250,
    // which reached anywhere.
    float maxFuel = 160.0f;
    // Fuel per frame at full thrust. 0.05 gives ~83 s of burn on a full tank:
    // enough to climb out of the home atmosphere (which alone took more than a
    // whole tank at the old 0.2), cross to a neighboring world, and land.
    float fuelBurn = 0.05f;
    // Fuel is made, not given (docs/gameplay.md, decision 10): the ship drops
    // in with a little over what a shaky landing takes (an autopilot burns
    // ~2.5 coming down from the drop, the atmosphere does most of the
    // braking), and F aboard turns carbon into fuel, this much a piece.
    float startFuel = 20.0f;
    // Coming down faster than this (world units a frame, against the ground)
    // blows the ship up. A ship that only falls through the home world's air
    // lands at about 6.7; a dive under power, or a fall onto a world without
    // air, is faster. (The old limit, 100, was never reached: nothing came down
    // too fast.)
    float blowSpeed = 9.0f;
    float fuelPerCarbon = 8.0f;
    float refuelRate = 0.0f;       // fuel per frame regained while landed (0 = off; it was 0.25, free fuel)
    float beamRange = 300.0f;
    float beamWidth = 20.0f;
    float planetDensity = 0.025f;  // applied live via Planet::setDensity
    float atmosphereScale = 0.4f;  // atmosphere top = baseRadius * (1 + scale)
    float atmosphereDrag = 0.015f;
    // Atmosphere scattering (see the atmosphere shader in main.cpp).
    float atmRayleighH = 1.5f;     // surface-dense blue falloff (low = thicker overhead sky)
    float atmRimH = 7.5f;          // rim-dense blue falloff (blue toward space)
    float atmMieH = 2.0f;          // haze falloff (higher = hugs the surface)
    float atmSunIntensity = 44.0f; // overall sky brightness
    float atmExtinction = 4.5f;    // sun-path extinction (sunset reddening)
    // Clouds (see the cloud shader in main.cpp).
    float cloudHeight = 0.8f;      // how far up the atmosphere the cloud band reaches (0..1)
    float cloudCoverage = 1.0f;    // cloud density / coverage (0 = clear, 1 = overcast)
    float cloudGroundClear = 200.0f; // world units of clear air over the ground before clouds start
    float cloudFalloff = 0.65f;    // how strongly coverage thins toward both band edges (0 = none, 1 = clouds only mid-band)
    float spaceHaze = 1.0f;        // max strength of the sky/cloud fill over the planet disk from space (1 = solid sky circle, 0 = planet stays bare)
    // Day/night terminator on the planet body (see the terminator shader in main.cpp).
    float nightDarkness = 0.16f;   // brightness of the deepest night side (0 = pitch black, 1 = no darkening)
    float nightSoftness = 0.30f;   // half-width of the terminator band in sunDot units (higher = softer, more gradual)
    // Pixels per world unit when on or near the ground. 1.8 puts the astronaut
    // (36 units tall) and the ship at about a twelfth of the screen height —
    // close enough to see who you are. (It was 0.2: a seven-pixel astronaut.)
    float cameraGroundZoom = 1.8f;
    float cameraFraming = 0.4f;
    // Speed look-ahead, seconds: the camera pulls back so that, at your
    // current speed, this much travel still fits in the frame. It is what
    // makes a close ground zoom flyable — zoomed in while you stand or walk,
    // wide while the ship is moving fast near the ground. 0 = off.
    float cameraSpeedLook = 2.2f;
    // On-foot movement. walkSpeed is the top running speed in world units per
    // frame (2.4 = about four body lengths a second; it was ~17, half a body
    // length every frame). jumpSpeed is the take-off speed: 3.0 clears a bit
    // over one body height on the home world and far more on a low-gravity
    // moon (it was 8: nine body heights at home).
    float walkSpeed = 2.4f;
    float jumpSpeed = 3.0f;
    // The jetpack's push, world units / frame^2 (gravity on the home world's
    // surface is 0.1). 0.115 lifts you at a tenth of what the old 0.25 did
    // there (net 0.015 against 0.15): a full tank climbs ~430 in ~4 s, where
    // 0.25 went up thousands. Under 0.1 it would only slow a fall at home.
    float jetpackThrust = 0.115f;
    // Sliding (Shift): the share of speed kept each frame on the ground
    // (walking keeps 0.85). At 0.99 a slope of 20 degrees at home gravity
    // settles near 3.4 units/frame, 35 degrees near 5.7; a 2.4 run slides on
    // ~240 units over flat ground.
    float slideGrip = 0.99f;
    // How far below screen center the ship sits when on the ground (fraction of
    // screen height): puts the horizon on the lower third so the sky gets the
    // frame. Eases back to centered as the ship climbs.
    float cameraHorizon = 0.14f;
    float horizonHaze = 0.7f;      // strength of the pale aerial haze band at the horizon
    float foreground = 1.0f;       // height of the dark near framing band (0 = off)
    // Edge vignette strength (1 = the full strip alphas in drawVignette, 0 =
    // off). The vignette pass existed before but was never flushed to the
    // screen; it is on at a gentle strength now that it actually draws.
    float vignette = 0.35f;
    // Drifting dust motes over the whole frame (0 = off, 1 = original
    // strength). Off by default: as small pale squares drawn in front of the
    // land they read as the starfield showing through the mountains.
    float motes = 0.0f;
    // The front strip of ground is solid where it passes in front of a hole —
    // except around a player who is down one, where it thins to this (0 =
    // vanishes there, 1 = stays solid and hides them).
    float frontVeil = 0.45f;
    // A hole is a darker shade of the ground it was cut in, darker the deeper
    // it goes (see holeShade in the body shader): it levels off at holeFloor x
    // the ground once it is holeDepth deep, so it never goes black.
    float holeFloor = 0.34f;
    float holeDepth = 150.0f;
    // How much ore is buried in the ground (deposits.cpp): scales every grid
    // square's chance of holding a vein. 1 = a find every ten seconds or so
    // of tunnelling; 0 = none.
    float oreRichness = 1.0f;
    // The drill beam, held on a clump of ore, burns it away (nothing is
    // collected): this many times longer than the collector takes to mine
    // it. 3 = about four seconds for gold.
    float oreBurn = 3.0f;
    // Water. waterLevel raises (+) or lowers (-) every sea by this many world
    // units, for looking at a world wetter or drier (what was placed to suit
    // the generated level — mesas, plants, the drop-in point — stays put).
    // waterTint is how strongly whatever is under water takes its color
    // (0 = clear as air, 1 = hidden).
    float waterLevel = 0.0f;
    float waterTint = 0.42f;
    // Enemies (main.cpp, "Night crawlers, cave bats and the blade").
    // `crawlers` scales how many come up at night at once and how often (1 =
    // two to four on screen, one every five to nine seconds; 0 = none).
    // `bats` scales how many of the caves' stalactites have a bat beside them
    // (1 = about a third; 0 = none). `biteHits` is how many hits a crawler's
    // or a bat's bite takes (a serpent's, one more).
    float crawlers = 1.0f;
    float bats = 1.0f;
    // Minutes before the roost of a bat that was killed has another. (It was
    // three; the user, 2026-11-30: "Bad guys respawn a little too quickly in
    // the cave.")
    float batBack = 8.0f;
    // Sea serpents: how readily one comes for a swimmer in deep water (0 = never).
    float serpents = 1.0f;
    float biteHits = 1.0f;
    // Health (main.cpp, hurt): hits when full; and, with the air gone, the
    // seconds between one hit and the next. (The user, 2026-12-04: "a
    // discrete amound of hits until you're dead", and the air bar "when it
    // reaches zero it take our discrete". Five and three are my numbers.)
    float hits = 5.0f;
    float airHurt = 3.0f;
    // Falling on foot (main.cpp, takeFall). A landing at up to fallSafe
    // (world units a frame) costs nothing: on the home world that is a fall
    // of about 125 units, four times the walker's height (a jump lands at
    // 3). Past it, hits, more of them fast as the speed grows (fallHits).
    // fallHurt scales that piece (0 = no fall damage).
    float fallSafe = 5.0f;
    float fallHurt = 1.0f;
    // The ship's exhaust as a fluid (graphics/plume.h): how much gas the
    // engine puts out (1 = as tuned; 0 = off, and the ship draws its old
    // flame cone instead).
    float plume = 1.0f;
    // The flame's colour: 0 = red-orange, 1 = blue-white (in between blends).
    float flameBlue = 0.0f;
    // Underground it is dark but for the lights you bring (drawCaveDark):
    // 1 = as dark as it gets, 0 = off (caves lit as on the surface).
    float caveDark = 1.0f;
    // ...and so is the land by night (main.cpp, "Dark nights"): how dark the
    // ground and what stands on it are where the sun is down, the sky left
    // as it is (1 = as dark as the caves, 0 = off: night as it was, dim).
    float nightDark = 1.0f;
    // The suit lamp underground: how far its pool of light reaches (world
    // units, 0 = no lamp) and how bright it is at your feet (0..1).
    float caveLamp = 115.0f;
    float caveLampBright = 0.05f;
    // How brightly the drawn blade lights the cave round you (0..1).
    float caveSwordBright = 0.9f;
    // How far the drawn sword's light reaches (world units; a cut adds a
    // little).
    float caveSwordReach = 100.0f;
    // How much of that light goes the way the blade points (0 = the same
    // all round .. 0.9): that much further ahead, that much less far behind.
    float caveSwordAim = 0.4f;
    // Seconds the blade stays pointed at the cursor after a cut,
    // before it goes back to the guard it is carried at.
    float swordReady = 3.0f;
    // Stand still on foot and the camera eases back to show more of the place:
    // after this many seconds, to this share of the usual zoom (1 = never).
    float idleAfter = 4.0f;
    float idleZoom = 0.6f;
    // Fish (entities/fish.h): how many of a world's stretches of water have a
    // school (1 = as tuned, 0 = no fish).
    float fish = 1.0f;
    // Infested worlds (world/infestation.h): 1 = as made, 0 = none (no nests,
    // every sky its own).
    float infest = 1.0f;
    // Rain and snow (main.cpp: fallAt, drawWeather). `weather` scales how much
    // of each world is under it at a time (1 = as tuned, 0 = never).
    // `weatherNow` pins how hard it is coming down where you are, on any
    // world with air (-1 = the fronts decide; 0..1), and `weatherKind` what
    // comes down (-1 = snow where it lands on snow; 0 = rain, 1 = snow): for
    // tuning the look.
    float weather = 1.0f;
    float weatherNow = -1.0f;
    float weatherKind = -1.0f;
    // How far the jetpack's flame lights the cave while it fires (0 = none).
    float caveJetLight = 130.0f;
    // Lift-off like a rocket's: hold W on the pad and the engine burns this
    // many seconds (big flames) before the ship lets go (0 = at once, as it
    // used to); then its push builds from a little over its weight to full
    // over liftSpool seconds, so it climbs off the pad slowly at first.
    float liftDelay = 1.0f;
    float liftSpool = 1.5f;
    // Sun-angle override for tuning time-of-day looks: -5 = auto day cycle;
    // 0..360 pins the sun's orbit angle (270 = noon over the spawn point,
    // ~350 = sunset there).
    float sunOverride = -5.0f;
};

inline Debug gDebug;
