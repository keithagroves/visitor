// The shots of the 2026-11-28 game update montage: what is new since the
// 11/17 one (trailers/2026-11-17). Each sets a scene up through the game's dev
// hooks (fast-forwarding on the virtual clock, no capture), then records a few
// seconds of real play into build/shots/<name>.mp4.
//
//   node shots.mjs                 # every shot
//   node shots.mjs trade water     # just these
//
// Needs the game served at http://localhost:8080 (python3 -m http.server 8080
// in build/), and for the `online` shot the local multiplayer server
// (cd server && npm start, port 9001).
//
// A new game (?notitle) owns nothing and starts on 20 fuel: every shot first
// gives itself the whole equipment ladder and a full tank (kit()).

import { launch } from '../rig.mjs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const HERE = path.dirname(fileURLToPath(import.meta.url));
const out = (name) => path.join(HERE, 'build', 'shots', name + '.mp4');
const W = 1920, H = 1080;
const DEG = Math.PI / 180;

// The game's own UI is sized for a desktop window; at video size the pickup
// feed, banners and inventory read better a little larger.
const UI_CSS = `
  #pickups, #event, #notice { zoom: 1.4; }
  #inventory { zoom: 1.35; }
  #trade { zoom: 1.3; }
  #namebox .nb-box { zoom: 1.45; }
  #chat { zoom: 1.45; }
  #peer-labels .tag { font-size: 16px !important; padding: 3px 8px !important; }
  #nav-labels .lbl { font-size: 15px !important; }
  #nav-labels .lbl .sub { font-size: 12px !important; }`;

// ---- reading the game --------------------------------------------------------

// Ship/astronaut state relative to the world it is on: the HUD altitude, speed
// up/down and sideways, and the angle around the world of ship / astronaut.
async function state(rig) {
    return rig.eval(() => {
        Module._debugDump();
        const d = window.GAME_DUMP;
        const b = d.bodies[d.dominant];
        const ux = d.x - b.x, uy = d.y - b.y, L = Math.hypot(ux, uy);
        const rvx = d.vx - b.vx, rvy = d.vy - b.vy;
        return {
            ...d,
            alt: parseFloat(document.getElementById('hud-alt').textContent),
            vUp: (rvx * ux + rvy * uy) / L,
            vSide: (rvx * -uy + rvy * ux) / L,
            shipAngle: Math.atan2(uy, ux) * 180 / Math.PI,
            astroAngle: Math.atan2(d.ay - b.y, d.ax - b.x) * 180 / Math.PI,
        };
    });
}

// A world point on screen, through the camera in a dump.
function toScreen(d, x, y) {
    const c = Math.cos(d.rotv * DEG), s = Math.sin(d.rotv * DEG);
    const dx = (x - d.fx) * d.scale, dy = (y - d.fy) * d.scale;
    return [W / 2 + c * dx - s * dy, H / 2 + s * dx + c * dy];
}

// Angle (degrees, around body `idx`) of the direction to the star.
async function sunAngle(rig, idx) {
    const d = await rig.dump();
    const p = d.bodies[idx], sun = d.bodies[0];
    return Math.atan2(sun.y - p.y, sun.x - p.x) / DEG;
}

// Pin the time of day: the sun `offset` degrees from overhead at the spot
// `angle` degrees around the world you are on (~85-90 = sunset).
const norm360 = (a) => ((a % 360) + 360) % 360;
const light = (rig, angle, offset) => rig.dbg({ sunOverride: norm360(angle + offset) });

// ---- driving it ----------------------------------------------------------------

// Bang-bang thrust toward an altitude (call once a frame).
function hover(rig, target, { maxRate = 2.5, gain = 0.03 } = {}) {
    const ctl = async () => {
        const s = await state(rig);
        const want = Math.max(-maxRate, Math.min(maxRate, (ctl.target - s.alt) * gain));
        if (s.vUp < want) await rig.down('w'); else await rig.up('w');
        return s;
    };
    ctl.target = target;
    return ctl;
}

// Come down to land: fast high up, ~1 unit/frame at touchdown.
function descend(rig, { maxRate = 9, minRate = 0.9, gain = 0.025 } = {}) {
    return async () => {
        const s = await state(rig);
        if (s.state !== 0) { await rig.up('w'); return s; }
        const want = -Math.min(maxRate, Math.max(minRate, s.alt * gain));
        if (s.vUp < want) await rig.down('w'); else await rig.up('w');
        return s;
    };
}

// Step the game (no capture) until done(state) or maxFrames.
async function fastForward(rig, maxFrames, perFrame, done) {
    let s;
    for (let i = 0; i < maxFrames; i++) {
        s = await perFrame(i);
        if (done && done(s, i)) break;
        await rig.step(1);
    }
    await rig.releaseAll();
    return s;
}

async function landShip(rig) {
    const ctl = descend(rig);
    const s = await fastForward(rig, 60 * 40, () => ctl(), (s) => s.state !== 0);
    if (s.state !== 1) throw new Error('landing failed, state ' + s.state);
    await rig.step(20);
}

async function tapKey(rig, k, adv, frames = 3) {
    await rig.down(k);
    for (let i = 0; i < frames; i++) await adv();
    await rig.up(k);
}

// Zoom the camera (negative = in), spread over a few frames.
async function zoom(rig, dy, frames = 10) {
    for (let i = 0; i < frames; i++) { await rig.wheel(dy / frames); await rig.step(1); }
}

// Hold the mining laser on something until it is gone. find(dump) returns
// its screen point, or null once it has come apart. adv() advances a frame
// (a recorder's frame() or a plain step).
async function laserOn(rig, find, adv, maxFrames = 400) {
    let pressed = false, n = 0;
    for (; n < maxFrames; n++) {
        const d = await rig.dump();
        const at = find(d);
        if (!at) break;
        await rig.mouse(at[0], at[1]);
        if (!pressed) { await rig.mouseDown(); pressed = true; }
        await adv();
    }
    await rig.mouseUp();
    return n;
}
const propAt = (i) => (d) => { const q = d.props.find((p) => p.i === i); return q && q.alive ? [q.x, q.y] : null; };
const itemAt = (i) => (d) => { const q = d.items.find((p) => p.i === i); return q && q.alive ? [q.x, q.y] : null; };
const oreAt = (i) => (d) => { const q = d.ores.find((p) => p.i === i); return q && !q.mined ? [q.x, q.y] : null; };
const onScreen = (q, m = 120) => q.x > m && q.x < W - m && q.y > m && q.y < H - m;

async function setTool(rig, mode, adv) {
    for (let k = 0; k < 2; k++) {
        const d = await rig.dump();
        if (d.tool === mode) return;
        await tapKey(rig, 'q', adv, 2);
        await adv();
    }
}

// Put the ship low over world `idx` (sunlit side, `dAng` degrees on from the
// sun direction) so it becomes the world you are on.
async function goToWorld(rig, idx, dAng, alt) {
    const sa = await sunAngle(rig, idx);
    await rig.call('debugWarpAngle', idx, sa + dAng, alt);
    await rig.step(30);
    return sa + dAng;
}

// ---- shots -------------------------------------------------------------------

const shots = {};

// Everything owned and a full tank (a new game has neither). `drive`: the star
// drive's level (1 = the 3 ly circle on the map, the clearest to look at).
async function kit(rig, { drive = 1 } = {}) {
    await rig.call('debugUpgrade', 3);
    await rig.call('debugSetUpgrade', 2, drive);
    await rig.call('debugSetFuel', 9999);
    for (const id of [2, 3, 4, 5, 6, 7, 8]) await rig.call('debugGive', id, 6);   // a few of every crystal
}
const homeOf = (d) => d.bodies.findIndex((b) => b.visited);

// The galaxy map, as the video shows it: no help text, and the header only
// where the shot wants it.
const MAP_BARE = `.gx-head, .gx-keys, #gx-mini, #gx-card, #galaxy::before, #galaxy::after { display: none !important; }`;
const MAP_CSS = `.gx-keys, .gx-sub, .gx-stats, #gx-whole, #gx-close { display: none !important; }
  .gx-head { zoom: 1.5; } #gx-mini { zoom: 1.45; } .gx-card { zoom: 1.45; }`;
const peek = (rig) => rig.eval(() => window.galaxy.peek());
const starAt = (rig, seed) => rig.eval((s) => { const f = Module.ccall('galaxyStar', 'string', ['number'], [s]).split(','); return { x: +f[1], y: +f[2], name: f[7] }; }, seed);
async function starOnScreen(rig, seed) {
    const p = await peek(rig), q = await starAt(rig, seed);
    return [(q.x - p.cx) * p.scale + W / 2, (q.y - p.cy) * p.scale + H / 2];
}
// A star in reach of seed 1 to jump to: the nearest one at least `min` light
// years off, to the right of home.
async function neighbour(rig, min = 1.2) {
    return rig.eval((min) => {
        const st = JSON.parse(Module.ccall('galaxyState', 'string', [], []));
        let best = null;
        for (let s = 2; s < 600; s++) {
            const f = Module.ccall('galaxyStar', 'string', ['number'], [s]).split(',');
            const dx = f[1] - st.px, dy = f[2] - st.py, d = Math.hypot(dx, dy);
            if (dx > 0.4 && d > min && d < 2.6 && (!best || d < best.d)) best = { seed: s, d, name: f[7] };
        }
        return best;
    }, min);
}

// Title: the whole galaxy, still (edit.py pushes in slowly).
shots.title = async (rig) => {
    await rig.goto(1, { hide: ['#event'], css: MAP_BARE });
    await rig.manual(true);
    await kit(rig);
    await rig.eval(() => { window.galaxy.open(); });
    await rig.step(2);
    await rig.eval(() => window.galaxy.goto(600, 600, 1080 / 1200 / 1.03));
    await rig.step(5);
    const rec = await rig.record(out('title'));
    await rec.play(7.8);
    await rec.close();
};

// The map's first look: the whole galaxy, then down to where you are in it.
shots.galaxy = async (rig) => {
    await rig.goto(1, { hide: ['#event'], css: MAP_CSS });
    await rig.manual(true);
    await kit(rig);
    await rig.step(10);
    const rec = await rig.record(out('galaxy'));
    await rec.play(0.15);
    await rig.eval(() => window.galaxy.open());
    await rec.play(5.4);
    await rec.close();
};

// Jump: well clear of the home world, the map up, a star picked, Jump, and
// the drive spooling up to white (stops before the page goes to the new star).
shots.jump = async (rig) => {
    await rig.goto(1, { hide: ['#event'], css: MAP_CSS + UI_CSS });
    await rig.manual(true);
    await kit(rig);
    let d = await rig.dump();
    const home = homeOf(d), moon = d.bodies.findIndex((b, i) => i > home && b.r < 9000);
    const away = Math.atan2(d.bodies[home].y - d.bodies[moon].y, d.bodies[home].x - d.bodies[moon].x) / DEG;
    await rig.call('debugWarpAngle', home, away, 74000);
    await rig.call('debugSetFuel', 9999);
    await rig.step(40);
    // Open and close the map once off camera: the next open goes straight to you.
    await rig.eval(() => { window.galaxy.open(); });
    await rig.step(200);
    await rig.eval(() => window.galaxy.close());
    await rig.step(20);
    const to = await neighbour(rig);
    console.log('jump target', JSON.stringify(to), 'why', (await rig.eval(() => JSON.parse(Module.ccall('galaxyState', 'string', [], [])).why)));
    const rec = await rig.record(out('jump'));
    const adv = () => rec.frame();
    await rec.play(0.5);
    await tapKey(rig, 'j', adv, 3);
    await rec.play(0.9);
    const [sx, sy] = await starOnScreen(rig, to.seed);
    await rig.mouse(sx, sy);
    await rec.play(0.25);
    await rig.page.mouse.down(); await adv(); await rig.page.mouse.up();
    await rec.play(1.2);
    const b = await rig.eval(() => { const r = document.getElementById('gx-jump').getBoundingClientRect(); return [r.x + r.width / 2, r.y + r.height / 2, document.getElementById('gx-jump').disabled]; });
    await rig.mouse(b[0], b[1]);
    await rec.play(0.35);
    await rig.page.mouse.down(); await adv(); await rig.page.mouse.up();
    await rig.park();
    await rec.play(2.5);
    await rec.close();
};

// A moon charted from orbit, named on the spot.
shots.name = async (rig) => {
    await rig.goto(1, { css: UI_CSS });
    await rig.manual(true);
    await kit(rig);
    await rig.step(240);                            // (the kit's pickup feed goes by)
    const d = await rig.dump();
    const home = homeOf(d), moon = d.bodies.findIndex((b, i) => i > home && b.r < 9000 && !b.found);
    await rig.call('debugWarpTo', moon);           // charted on the next frame: the banner comes up
    const rec = await rig.record(out('name'));
    const adv = () => rec.frame();
    await rec.play(1.5);
    await tapKey(rig, 'n', adv, 3);
    await rec.play(0.7);
    for (const ch of 'Halcyon') { await rig.page.keyboard.type(ch); await rec.play(0.1); }
    await rec.play(0.6);
    await rig.page.keyboard.press('Enter');
    await rec.play(2.2);
    await rec.close();
};

// Click a page element (CSS selector) while recording: the pointer goes there,
// a moment, then the click.
async function clickEl(rig, rec, sel, pause = 0.3) {
    const b = await rig.eval((q) => { const e = document.querySelector(q); if (!e) return null; const r = e.getBoundingClientRect(); return [r.x + r.width / 2, r.y + r.height / 2]; }, sel);
    if (!b) { console.log('no element', sel); return; }
    await rig.mouse(b[0], b[1]);
    await rec.play(pause);
    await rig.page.mouse.down(); await rec.frame(); await rig.page.mouse.up();
}

// A trading post up in the snow on the first system's home world (post 1:
// its locals wear winter clothes): walk up, open trade, sell; then the
// Equipment tab and Star drive II built.
shots.trade = async (rig) => {
    // (the panel a little smaller and higher: the caption goes bottom left)
    await rig.goto(1, { hide: ['#event'], css: UI_CSS + ' #trade { zoom: 1.18 !important; top: 44% !important; }' });
    await rig.manual(true);
    await kit(rig);
    await landShip(rig);
    await rig.call('debugVisitOutpost', 1, 120);
    let d = await rig.dump();
    const post = d.posts[1];
    await light(rig, post.angle, 28);
    for (const id of [2, 3, 4, 5, 6, 7, 8]) await rig.call('debugGive', id, 20);
    await rig.call('debugGive', 1, 60);                      // ferrite, to sell
    await rig.call('debugGive', 11, 45);                     // gold
    await rig.call('debugGive', 200, 6000);                  // credits
    await rig.step(260);
    await zoom(rig, -200, 20);
    await rig.step(40);
    d = await rig.dump();
    const side = Math.sign(d.posts[1].along) || 1;
    console.log('post', JSON.stringify(d.posts[1]));
    // The panel opens on Equipment (the drive is ready to build): build it;
    // then Sell & buy, and the ferrite sold.
    let rec = await rig.record(out('trade'));
    await rec.play(1.4, { cues: [[0.1, () => rig.down(side > 0 ? 'd' : 'a')]] });
    await rig.up(side > 0 ? 'd' : 'a');
    await rec.play(0.3);
    await rec.tap('e', 3);
    await rec.play(1.8);
    await clickEl(rig, rec, '#trade .tp-tab[data-tab="goods"]', 0.3);
    await rec.play(0.8);
    const sellSel = await rig.eval(() => {
        const rows = [...document.querySelectorAll('#trade-sell .trade-row')];
        const i = rows.findIndex((r) => /ferrite/i.test(r.textContent));
        if (i < 0) return null;
        rows[i].id = 'sell-me';
        return '#sell-me .act .trade-btn:last-child';
    });
    if (sellSel) await clickEl(rig, rec, sellSel, 0.35);
    await rec.play(1.4);
    await rec.close();

    rec = await rig.record(out('gear'));
    await rec.play(0.3);
    await clickEl(rig, rec, '#trade .tp-tab[data-tab="gear"]', 0.3);
    await rec.play(0.6);
    await clickEl(rig, rec, '#trade-upgrades .gear-tile[data-up="2"]', 0.3);
    await rec.play(0.9);
    await clickEl(rig, rec, '#trade-build', 0.35);
    await rec.play(2.0);
    await rec.close();
    console.log('drive now', (await rig.dump()).upgrades[2]);
};

// Coming down onto a lake on the home world, and floating there.
shots.water = async (rig) => {
    await rig.goto(6, { hide: ['#event'], css: UI_CSS });
    await rig.manual(true);
    await kit(rig);
    await landShip(rig);
    let ang = await rig.call('debugFindWater', 1, 900);
    if (ang < -999) ang = await rig.call('debugFindWater', -1, 900);
    const d = await rig.dump();
    console.log('water at', ang);
    await rig.call('debugWarpAngle', homeOf(d), ang, 700);
    await rig.step(20);
    const ctl = descend(rig, { maxRate: 5, minRate: 0.9, gain: 0.02 });
    const rec = await rig.record(out('water'));
    let downAt = -1;
    await rec.play(10, {
        each: async (t) => {
            const s = await ctl();
            if (s.state !== 0 && downAt < 0) { downAt = t; console.log('down at', t.toFixed(2), 'overWater', s.overWater, 'state', s.state); }
            if (downAt >= 0 && t > downAt + 2.6) return 'stop';
        },
    });
    await rec.tap('e', 3);
    await rec.play(2.4);
    await rec.close();
};

// Night at the ranch: a crawler comes up and gets the light sword.
shots.crawlers = async (rig) => {
    await rig.goto(6, { hide: ['#event'], css: UI_CSS });
    await rig.manual(true);
    await kit(rig);
    await rig.dbg({ crawlers: 0.1 });
    await landShip(rig);
    // A spot away from the herd and from every post (a post's lantern keeps
    // crawlers off).
    let spot = -88.4;
    {
        const d0 = await rig.dump();
        for (const a of [-91.8, -92.6, -93.4, -87.6, -86.8, -94.2]) {
            const near = d0.posts.map((q) => Math.abs((((q.angle - a) % 360) + 540) % 360 - 180) * 558).reduce((m, v) => Math.min(m, v), 1e9);
            if (near > 700) { spot = a; break; }
        }
    }
    console.log('crawler spot', spot);
    await light(rig, spot, 120);
    await tapKey(rig, 'e', () => rig.step(1), 3);
    await rig.step(40);
    await rig.call('debugTeleportAngle', spot);
    await rig.step(90);
    await tapKey(rig, '3', () => rig.step(1), 3);
    await zoom(rig, -520, 24);
    await rig.step(60);
    console.log('spawn', await rig.call('debugSpawnCrawler', 300), 'sun here', (await rig.dump()).sunHere);
    await rig.step(20);
    const rec = await rig.record(out('crawlers'));
    let cuts = 0, last = -9;
    await rec.play(6.5, {
        cues: [[2.6, () => rig.call('debugSpawnCrawler', -280)]],
        each: async (t) => {
            const d = await rig.dump();
            const [ax, ay] = toScreen(d, d.ax, d.ay);
            const c = d.crawlers.filter((q) => q.hp > 0).sort((p, q) => Math.abs(p.x - ax) - Math.abs(q.x - ax))[0];
            if (!c) { await rig.mouse(ax + 200, ay - 40); return; }
            await rig.mouse(c.x, c.y);
            if (Math.hypot(c.x - ax, c.y - ay) < 50 * d.scale && t - last > 0.3) {
                last = t; cuts++;
                await rig.page.mouse.down(); await rec.frame(); await rig.page.mouse.up();
            }
        },
    });
    await rec.close();
    console.log('cuts', cuts, 'crawlers left', (await rig.dump()).crawlers.length);
};

// Down in the ice cave, flares thrown into the dark (the cave's bats come
// out into the light: a shot of bats alone did not read).
shots.flares = async (rig) => {
    await rig.goto(6, { hide: ['#event'], css: UI_CSS });
    await rig.manual(true);
    await kit(rig);
    await rig.call('debugGive', 300, 8);
    await landShip(rig);
    await rig.call('debugTeleportProp', 537);
    await rig.step(120);
    await zoom(rig, -420, 20);
    await rig.step(260);
    const d = await rig.dump();
    console.log('flares', d.flares, 'inHole', d.inHole);
    const rec = await rig.record(out('flares'));
    const at = async (dx, dy) => { const dd = await rig.dump(); const [ax, ay] = toScreen(dd, dd.ax, dd.ay); await rig.mouse(ax + dx, ay + dy); };
    await rec.play(0.6);
    await at(-380, -120); await rec.tap('g', 3);
    await rec.play(1.4);
    await at(420, -60); await rec.tap('g', 3);
    await rec.play(1.2, { cues: [[0.1, () => rig.down('d')]] });
    await rig.up('d');
    await at(300, -200); await rec.tap('g', 3);
    await rec.play(1.6);
    await rec.close();
};

// Online: another player's ship parked by yours, them standing beside it,
// and a transmission from them. (Needs server/ running on port 9001.)
shots.online = async (rig) => {
    const other = await launch();
    // Colours that tell the two apart: Ann purple (as in the other shots), Kai green.
    await other.page.context().addInitScript(() => { try { localStorage.setItem('visitor:hue', '125'); } catch (e) {} });
    await rig.page.context().addInitScript(() => { try { localStorage.setItem('visitor:hue', '280'); } catch (e) {} });
    try {
        await other.goto(6, { query: 'online=Kai' });
        // (the chat to the right: the caption sits bottom left)
        await rig.goto(6, { hide: ['#event'], css: UI_CSS + ' #chat { left: auto !important; right: 70px !important; bottom: 70px !important; }', query: 'online=Ann' });
        await other.call('debugUpgrade', 3);
        await other.call('debugParkAt', -89.55);
        await other.wait(300);
        await other.call('debugTeleportAngle', -89.72);
        await rig.manual(true);
        await kit(rig);
        await landShip(rig);
        await light(rig, -90, 40);
        await tapKey(rig, 'e', () => rig.step(1), 3);
        await rig.step(30);
        await rig.call('debugTeleportAngle', -89.25);      // a little way off, to walk over to Kai
        await zoom(rig, -380, 20);
        for (let i = 0; i < 120; i++) { await rig.step(1); await rig.wait(10); }
        const d = await rig.dump();
        const [ax] = toScreen(d, d.ax, d.ay);
        const kaiX = await rig.eval(() => { const e = [...document.querySelectorAll('#peer-labels > *')].find((x) => /Kai/.test(x.textContent) && x.offsetParent); if (!e) return null; const r = e.getBoundingClientRect(); return r.x + r.width / 2; });
        const walk = kaiX !== null && kaiX < ax ? 'a' : 'd';
        console.log('online', d.online, 'Ann at', Math.round(ax), 'Kai tag at', kaiX, 'walk', walk);
        const rec = await rig.record(out('online'));
        await rec.play(3.2, { cues: [[0.2, () => rig.down(walk)], [1.9, () => rig.up(walk)]], each: () => rig.wait(8) });
        await other.eval(() => { document.getElementById('chat-input').value = 'Hey! Race you to the moon?'; window.chat.send(); });
        await rec.play(2.8, { each: () => rig.wait(8) });
        await rec.close();
    } finally {
        await other.close();
    }
};

// On a tablet or phone: the touch pad, landing and stepping out.
shots.phone = async (rig) => {
    await rig.goto(6, { hide: ['#event'], query: 'touch' });
    await rig.manual(true);
    await kit(rig);
    await light(rig, -90, 35);
    const ctl = descend(rig);
    await fastForward(rig, 60 * 40, () => ctl(), (s) => s.alt < 260);
    const rec = await rig.record(out('phone'));
    let downAt = -1;
    await rec.play(8, {
        each: async (t) => {
            const s = await ctl();
            if (s.state === 1 && downAt < 0) downAt = t;
            if (downAt >= 0 && t > downAt + 0.6) return 'stop';
        },
    });
    await rec.tap('e', 3);
    await rec.play(2.4, { cues: [[0.4, () => rig.down('d')]] });
    await rec.close();
};
shots.phone.phone = true;

// Lift off on the new exhaust, and climb away (a little sped up).
shots.liftoff = async (rig) => {
    await rig.goto(6, { hide: ['#event'] });
    await rig.manual(true);
    await kit(rig);
    await light(rig, -90, 55);
    await landShip(rig);
    await zoom(rig, -120, 10);
    await rig.step(60);
    const rec = await rig.record(out('liftoff'), { speed: 2 });
    await rec.play(15, { cues: [[0.5, () => rig.down('w')]] });
    await rec.close();
};

// ---- main --------------------------------------------------------------------

const want = process.argv.slice(2);
const names = want.length ? want : Object.keys(shots);
for (const n of names) if (!shots[n]) throw new Error('no shot ' + n);
let rig = null, phone = null;
try {
    for (const n of names) {
        const t0 = Date.now();
        if (shots[n].phone) {
            // laid out like a tablet: half the video's size, captured at full
            phone = phone || await launch({ width: W / 2, height: H / 2, scale: 2 });
            await shots[n](phone);
        } else {
            rig = rig || await launch();
            await shots[n](rig);
        }
        console.log(`${n}: ${((Date.now() - t0) / 1000).toFixed(1)} s`);
    }
} finally {
    if (rig) await rig.close();
    if (phone) await phone.close();
}
