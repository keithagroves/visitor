# Visitor

A 2D space-exploration game that runs in the browser. It's written in C++ and
OpenGL ES 3.0, and compiled to WebAssembly and WebGL 2 with Emscripten.

**[Play it here →](https://visitor.quest)**

You fly a small lander through a procedurally generated solar system. Beam
cows up from the home world, then step outside in a jetpack to dig into the
crust, mine ore and explore caves. Sell what you find to the locals at their
trading posts, buy upgrades, and fly on to chart the next planet.

- **A new solar system from every seed.** One number generates the star,
  4–6 planets, their moons, and each world's colours, sky, clouds, terrain,
  gravity and name.
- **Fully destructible planets.** Each world is a huge solid body that you can
  cut into anywhere. It has natural caves, buried ore, and water that floods
  the holes you dig.
- **Deep cave networks.** Under most caves the rock is honeycombed: up to
  thirty rooms on many levels, as far as 1,900 units down, joined by ramps,
  winding tunnels, chutes you slide down and wells you drop into. They
  branch, loop and dead-end, and each one ends in a vault.
- **Chests and galaxy stones.** There are chests in the caves, more of them
  the deeper you go. Some hold a galaxy stone: set two of the eight in your
  suit, and each changes how you play, from a lamp that lights the dark to
  a second jump in mid-air. Three are common, three rare and two legendary:
  the rarer the stone, the deeper the chest it waits in, and the gold chest
  in a deep vault holds the rarest.
- **Real orbital flight.** Gravity falls off with distance, planets and moons
  follow Kepler orbits, and atmospheric drag lets you burn off speed and set
  down gently.
- **Computed skies.** Rayleigh and Mie atmospheric scattering, sunsets, drifting
  clouds and a day/night terminator, all drawn by full-screen shader passes.

> Visitor is still in active development. Expect rough edges and missing
> features.

## Controls

**In the ship**

| Input | Action |
|---|---|
| W / ↑ | Thrust |
| A / D | Rotate |
| Space | Tractor beam |
| E | Leave / board the ship |
| Hold F | Make fuel from the carbon you carry (or hold the FUEL gauge) |
| M | System map |
| T | Warp, in open space: the ship runs ahead along the way it is going (x4, then x16), and comes out of it at the speed it went in |
| P | Autopilot: takes the ship into a low orbit round the world it is near, and holds it there. It also comes on by itself as you come up on a world; steer to take the ship back |
| J | Jump to the next star, once you have built a star drive |
| Mouse wheel or + / − | Zoom |
| R | Call for a rescue after a crash, or when out of fuel |

**On foot**

| Input | Action |
|---|---|
| A / D | Walk (and steer in the air) |
| W | Jump |
| Space | Jetpack |
| Hold mouse button | Fire your tool at the cursor |
| 1 / 2 | Take the beam or the blade in hand (Q swaps them; so does a click on the item bar). The beam takes what you hold it on (plants, rocks, crystals, ore) and digs where you hold it on bare ground |
| 3 | Throw a flare, once you have some |
| 4 | Scan for ore, once you have a scanner |
| 5 | Take a module in hand, once a trader has made you one: the pointer shows where it would go, a click builds it |
| F | Breathe carbon into the suit (or click the SUIT bar) |
| E | Trade, when standing at a trader's stall; open a chest, down in a cave (so does a right click); open the store, inside a module of yours |
| W / S | On the ladder between two stacked modules: climb up, climb down |
| Tab or I | Your pack, the ship's hold, and the galaxy stones you have found (two are set in your suit: change them aboard your ship or in a module) |

### URL options

- `?seed=1234` plays a specific solar system, away from everyone else.
  Without it you return to your saved game's system, or start where
  everyone starts: the first system of the shared universe.
- `?server=ws://host:9001` picks the multiplayer server (see below). By
  default a page on your own machine uses port 9001 on the same host, and
  the published page uses the hosted server.
- `?debug` turns on the developer panel, with live tuning sliders, warps
  between worlds and new random systems. This setting is remembered on your
  browser; `?debug=0` turns it off again.

## Building

You need the [Emscripten SDK](https://emscripten.org/docs/getting_started/downloads.html):

```bash
git clone https://github.com/emscripten-core/emsdk.git
cd emsdk && ./emsdk install latest && ./emsdk activate latest
source ./emsdk_env.sh
```

Then build from the repo root, and serve the output over HTTP. Browsers won't
load WebAssembly from `file://` URLs.

```bash
./build.sh
cd build && python3 -m http.server 8080
# open http://localhost:8080/game.html
```

Every push to `main` builds and deploys the game to GitHub Pages
([.github/workflows/deploy.yml](.github/workflows/deploy.yml)).

### Playing together

Multiplayer has two interchangeable servers that speak the same messages: a
small [uWebSockets.js](https://github.com/uNetworking/uWebSockets.js) server
in [server/](server/) to run on your own machine, and a Cloudflare Worker in
[worker/](worker/) for hosting. Each star system (seed) is a room: everyone in
it shares one clock, so the planets are in the same place for all, and every
change anyone makes to the world (tunnels, mined ore and cave formations, cut
plants, a trader's stock) is kept in order and sent to everyone, including
players who join later. You see the players at the same world as you. Your
own progress (credits, equipment, what you carry) stays in your browser.

```bash
cd server && npm install && npm start      # ws://localhost:9001
```

**Play** on the title screen goes online, carrying on from your saved game
if you have one; if the server cannot be reached you play alone. Everyone shares one
universe: a new game starts in the same first system, near one of its home
world's trading posts, and a jump leads on to the same next system for
everyone. For a system of your own, share a link with a seed
(`game.html?seed=1234`). For your own server, point everyone at it with
`?server=ws://your-host:9001`. A page served over HTTPS
(like GitHub Pages) needs a `wss://` server behind TLS. This server keeps
rooms in memory: restarting it starts every system's world afresh.

#### Hosting it for free (Cloudflare)

[worker/](worker/) is the same server as a Cloudflare Worker with one
Durable Object per star system, which fits Cloudflare's free plan. There, a
system's world is saved: it stays dug after everyone leaves and through
restarts.

```bash
cd worker && npm install
npm run dev                  # try it locally: ws://localhost:8787, no account
npx wrangler login           # once: a free Cloudflare account
npm run deploy               # wss://visitor-server.<your-subdomain>.workers.dev
```

The published game uses the one deployed at
`wss://visitor-server.team-channel.workers.dev` (`HOSTED_SERVER` in
[shell.html](shell.html); change it there for your own deployment). The free plan allows 100,000
requests a day, where 20 incoming messages count as one request. A player
moving about sends about 10 messages a second, and one standing still
sends 1. That comes to roughly 50 player-hours a day of active play,
and more when people stand around. A room is billed for the time it
is awake, and a busy room stays awake. The free plan allows about 29
room-hours of that a day, so several small groups in different systems
can reach that limit before the request limit. Past a limit, the
server stops until 00:00 UTC; nothing is charged.

## How it's put together

```
src/
├── core/       main loop, game state, camera, shader passes, trading, debug knobs
├── entities/   the lander, the astronaut, cows
├── world/      solar-system generation, planets, destructible terrain, caves,
│               ore deposits, water, trading posts
├── graphics/   immediate-mode 2D batch renderer, shader helper, the exhaust's fluid solver
├── input/      browser keyboard/mouse bridge
└── math/       Vec2/Mat3 (degree-based trig), Perlin noise
shell.html      the page around the game: title, HUD, inventory, trading UI, multiplayer client, debug panel
server/         the multiplayer server (Node + uWebSockets.js)
worker/         the same server, hosted: a Cloudflare Worker + Durable Objects
```

The architecture docs start at [docs/overview.md](docs/overview.md), and the
visual rules are in [docs/art-style.md](docs/art-style.md).

## Acknowledgements

- Visitor started as a C++ port of *cow-abductor*, an earlier p5.js game by
  the same author.
- The sky and lighting work drew on Maxime Heckel's
  [shader articles](https://blog.maximeheckel.com/) on atmospheric scattering
  and volumetric light, and on Sébastien Hillaire's
  [*A Scalable and Production Ready Sky and Atmosphere Rendering Technique*](https://sebh.github.io/publications/egsr2020.pdf).
- The ship's exhaust is Jos Stam's *Stable Fluids*, built from the walkthrough
  [Navier-Stokes fluid simulation explained with Godot](https://myzopotamia.dev/navier-stokes-fluid-simulation-explained-with-godot).
- The art direction takes cues from *A Short Hike*.

## License

[PolyForm Noncommercial 1.0.0](LICENSE). You're free to read, use, modify and
share this code for anything that doesn't make money: playing, learning,
teaching, hobby projects.

If you want to use it in something that does make money (selling it, running
it with ads, building it into a paid product), ask first by
[opening an issue](https://github.com/keithagroves/visitor/issues).
