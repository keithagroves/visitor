// The tutorial's clips: a few seconds each of how a step of the first jobs
// is done, shown looping under the task line (shell.html: setObjective;
// main.cpp: objective() names the clip). Recorded from the game itself with
// the capture rig, cropped to the part that matters, with a cursor and the
// key being pressed drawn on (headless Chrome has no cursor of its own).
//
//   (serve a build, e.g. cd build && python3 -m http.server 8099)
//   cd trailers && node tutorial_clips.mjs http://localhost:8099 [walk|jump|jet|gather|fuel|drill|blade]
//
// Writes assets/tutorial/<name>.mp4 (build.sh copies them into the build).
// Record them again when the look of what they show changes.
import { launch } from './rig.mjs';
import { spawnSync } from 'child_process';
import fs from 'fs';
import os from 'os';
import path from 'path';
import { fileURLToPath } from 'url';

const base = process.argv[2] || 'http://localhost:8099';
const only = process.argv[3] || '';
const here = path.dirname(fileURLToPath(import.meta.url));
const outDir = path.join(here, '..', 'assets', 'tutorial');
const tmpDir = path.join(os.tmpdir(), 'visitor-tutorial-raw');   // the uncropped recordings
fs.mkdirSync(outDir, { recursive: true });
fs.mkdirSync(tmpDir, { recursive: true });

const W = 1280, H = 720, FPS = 30;
// What is drawn on: a cursor (with a ring while the button is held), a key
// cap, and the pickup feed brought in by the figure (where the crop sees it).
const OVERLAY_CSS = `
#rec-cursor { position: fixed; z-index: 999; width: 26px; height: 26px; pointer-events: none; transform: translate(-3px, -2px); }
#rec-cursor svg { width: 100%; height: 100%; filter: drop-shadow(0 1px 2px rgba(0,0,0,.6)); }
#rec-cursor .ring { position: absolute; left: -16px; top: -15px; width: 34px; height: 34px; border-radius: 50%;
  border: 3px solid #8fffe0; opacity: 0; }
#rec-cursor.down .ring { opacity: 1; animation: rec-ring 0.7s ease-out infinite; }
@keyframes rec-ring { from { transform: scale(0.6); opacity: 1; } to { transform: scale(1.3); opacity: 0.2; } }
#rec-key { position: fixed; z-index: 999; display: none; align-items: center; gap: 8px; padding: 6px 10px; border-radius: 9px;
  background: rgba(6, 12, 20, 0.82); border: 1px solid rgba(143, 255, 224, 0.5); color: #e8eef5;
  font: 600 17px -apple-system, BlinkMacSystemFont, 'Segoe UI', Roboto, sans-serif; }
#rec-key b { min-width: 30px; height: 30px; padding: 0 7px; border-radius: 7px; background: #8fffe0; color: #06241f;
  display: inline-flex; align-items: center; justify-content: center; font: 800 18px 'SFMono-Regular', Menlo, monospace;
  box-shadow: 0 3px 0 #3d9c86; }
#rec-key.held b { transform: translateY(2px); box-shadow: 0 1px 0 #3d9c86; }
`;
const CURSOR_SVG = '<svg viewBox="0 0 24 24"><path d="M3 2 L3 20 L8 15.5 L11.5 23 L14.5 21.6 L11 14.4 L18 14.4 Z" fill="#fff" stroke="#111" stroke-width="1.4" stroke-linejoin="round"/></svg>';

async function setup(rig) {
    await rig.goto(1, { clean: false, hide: ['#toast', '#message', '#event', '#hud .keys', '#chat', '#notice', '#hud-obj-clip', '#topstack', '#way'] });
    await rig.dbg({ weather: 0, crawlers: 0, bats: 0, sunOverride: 268, idleAfter: 999 });
    await rig.page.addStyleTag({ content: OVERLAY_CSS });
    await rig.eval((svg) => {
        const c = document.createElement('div');
        c.id = 'rec-cursor';
        c.innerHTML = svg + '<div class="ring"></div>';
        c.style.left = '-100px';
        document.body.appendChild(c);
        const k = document.createElement('div');
        k.id = 'rec-key';
        document.body.appendChild(k);
    }, CURSOR_SVG);
}
const tap = async (rig, k) => { await rig.down(k); await rig.wait(250); await rig.up(k); };
async function stepOut(rig) {
    for (let i = 0; i < 10; i++) { await rig.wait(700); if ((await rig.dump()).walking) return; await tap(rig, 'e'); }
    throw new Error('could not step out');
}
// The cursor: moved for the game and drawn for the clip.
async function mouseTo(rig, x, y) {
    await rig.page.mouse.move(x, y);
    await rig.eval(([x, y]) => { const c = document.getElementById('rec-cursor'); c.style.left = x + 'px'; c.style.top = y + 'px'; }, [x, y]);
}
async function mouseHeld(rig, down) {
    if (down) await rig.page.mouse.down(); else await rig.page.mouse.up();
    await rig.eval((d) => document.getElementById('rec-cursor').classList.toggle('down', d), down);
}
// The key cap: shown (pressed or not) at a place, with words after it, or hidden.
async function keyCap(rig, key, words, x, y, held) {
    await rig.eval(([key, words, x, y, held]) => {
        const k = document.getElementById('rec-key');
        if (!key) { k.style.display = 'none'; return; }
        k.innerHTML = '<b>' + key + '</b>' + (words ? '<span>' + words + '</span>' : '');
        k.style.display = 'flex'; k.style.left = x + 'px'; k.style.top = y + 'px';
        k.classList.toggle('held', !!held);
    }, [key, words, x, y, held]);
}
async function markOnScreen(rig) {
    await rig.eval(() => Module._debugWay());
    const w = await rig.eval(() => window.WAY_NOW);
    return { x: w.sx * W, y: w.sy * H, w };
}
// The raw recording, cropped, scaled and faded in and out (it loops).
function finish(raw, name, crop, seconds) {
    const out = path.join(outDir, name + '.mp4');
    const [cw, ch, cx, cy] = crop;
    const fade = 0.35;
    const r = spawnSync('ffmpeg', ['-y', '-loglevel', 'error', '-i', raw,
        '-vf', `crop=${cw}:${ch}:${cx}:${cy},scale=480:270:flags=lanczos,fade=t=in:st=0:d=${fade},fade=t=out:st=${(seconds - fade).toFixed(2)}:d=${fade}`,
        '-an', '-c:v', 'libx264', '-profile:v', 'main', '-preset', 'slow', '-crf', '27', '-pix_fmt', 'yuv420p', '-movflags', '+faststart', out],
        { stdio: 'inherit' });
    if (r.status !== 0) throw new Error('ffmpeg failed for ' + name);
    console.log(name, (fs.statSync(out).size / 1024).toFixed(0) + ' KB');
}

// The first steps out of the ship (moveStep in main.cpp): walk, jump, and
// the jetpack. Out of the ship and clear of it, on open ground.
async function onFoot(rig) {
    await rig.call('debugParkAt', -93);
    await rig.wait(2500);
    await stepOut(rig);
    await rig.call('debugTeleportAngle', -91.6);     // clear of the ship
    await rig.wait(1500);
}
// Close on the figure (it stands near the middle, a little low): the
// jetpack's crop is taller, for the climb. The key cap sits in the crop's
// top left.
const MOVE_CROP = [480, 270, W / 2 - 240, H / 2 - 60];
const JET_CROP = [560, 315, W / 2 - 280, H / 2 - 115];
let MOVE_KEY = [MOVE_CROP[2] + 14, MOVE_CROP[3] + 12];
// A key held for a while, its cap shown down while it is.
async function holdKey(rig, rec, key, cap, words, seconds) {
    await keyCap(rig, cap, words, MOVE_KEY[0], MOVE_KEY[1], true);
    await rig.down(key);
    await rec.play(seconds);
    await rig.up(key);
    await keyCap(rig, cap, words, MOVE_KEY[0], MOVE_KEY[1], false);
}

// Walk: D, a few strides right; A, back left.
async function walk() {
    const rig = await launch({ width: W, height: H, base });
    await setup(rig);
    await onFoot(rig);
    const raw = path.join(tmpDir, 'walk-raw.mp4');
    const rec = await rig.record(raw, { fps: FPS });
    await keyCap(rig, 'D', 'walk right', MOVE_KEY[0], MOVE_KEY[1], false);
    await rec.play(0.5);
    await holdKey(rig, rec, 'd', 'D', 'walk right', 1.4);
    await rec.play(0.4);
    await keyCap(rig, 'A', 'walk left', MOVE_KEY[0], MOVE_KEY[1], false);
    await rec.play(0.3);
    await holdKey(rig, rec, 'a', 'A', 'walk left', 1.4);
    await rec.play(0.6);
    await rec.close();
    const seconds = rec.n / FPS;
    await rig.close();
    finish(raw, 'walk', MOVE_CROP, seconds);
}

// Jump: W, twice.
async function jump() {
    const rig = await launch({ width: W, height: H, base });
    await setup(rig);
    await onFoot(rig);
    const raw = path.join(tmpDir, 'jump-raw.mp4');
    const rec = await rig.record(raw, { fps: FPS });
    await keyCap(rig, 'W', 'jump', MOVE_KEY[0], MOVE_KEY[1], false);
    await rec.play(0.5);
    for (let n = 0; n < 2; n++) {
        await holdKey(rig, rec, 'w', 'W', 'jump', 0.2);
        await rec.play(1.3);
    }
    await rec.close();
    const seconds = rec.n / FPS;
    await rig.close();
    finish(raw, 'jump', MOVE_CROP, seconds);
}

// Jetpack: hold Space, up off the ground on the jet, and let go to come down.
async function jet() {
    const rig = await launch({ width: W, height: H, base });
    await setup(rig);
    await onFoot(rig);
    MOVE_KEY = [JET_CROP[2] + 14, JET_CROP[3] + 12];
    const raw = path.join(tmpDir, 'jet-raw.mp4');
    const rec = await rig.record(raw, { fps: FPS });
    await keyCap(rig, 'Space', 'hold', MOVE_KEY[0], MOVE_KEY[1], false);
    await rec.play(0.5);
    await holdKey(rig, rec, 'Space', 'Space', 'hold', 1.6);
    await rec.play(1.8);
    await rec.close();
    const seconds = rec.n / FPS;
    await rig.close();
    finish(raw, 'jet', JET_CROP, seconds);
    MOVE_KEY = [MOVE_CROP[2] + 14, MOVE_CROP[3] + 12];
}

// Gather: take the beam (1), then hold the mouse button on a plant until it
// comes apart and its carbon flies to you, and once more.
async function gather() {
    const rig = await launch({ width: W, height: H, base });
    await setup(rig);
    await rig.call('debugParkAt', -93);
    await rig.wait(2500);
    await stepOut(rig);
    await tap(rig, '2');                          // the blade in hand: the clip takes the beam
    await rig.wait(400);
    // The pickup feed, beside the figure, where the crop sees it.
    await rig.page.addStyleTag({ content: '#pickups { right: auto !important; left: calc(50% + 70px) !important; bottom: auto !important; top: calc(50% - 150px) !important; flex-direction: column !important; }' });
    await mouseTo(rig, W / 2 + 40, H / 2 - 80);
    const raw = path.join(tmpDir, 'gather-raw.mp4');
    const rec = await rig.record(raw, { fps: FPS });
    const keyAt = [W / 2 - 290, H / 2 - 150];
    await rec.play(0.6);
    await keyCap(rig, '1', 'the beam', keyAt[0], keyAt[1], true);
    await rig.down('1'); await rec.play(0.15); await rig.up('1');
    await keyCap(rig, '1', 'the beam', keyAt[0], keyAt[1], false);
    await rec.play(0.6);
    await keyCap(rig, '');
    // Over to the nearest plant (the waypoint's mark is on it), and hold.
    for (let n = 0; n < 2; n++) {
        await rec.play(0.15);
        const m = await markOnScreen(rig);
        const from = await rig.eval(() => { const c = document.getElementById('rec-cursor'); return [parseFloat(c.style.left), parseFloat(c.style.top)]; });
        const steps = 14;
        for (let i = 1; i <= steps; i++) {
            const t = i / steps, e = t * t * (3 - 2 * t);
            await mouseTo(rig, from[0] + (m.x - from[0]) * e, from[1] + (m.y - from[1]) * e);
            await rec.frame();
        }
        await mouseHeld(rig, true);
        // Hold until it is taken (the mark moves on), or 3 s.
        const goal = m.w;
        for (let i = 0; i < FPS * 3; i++) {
            await rec.frame();
            if (i % 5 === 4) {
                await rig.eval(() => Module._debugWay());
                const now = await rig.eval(() => window.WAY_NOW);
                if (Math.abs(now.sx - goal.sx) + Math.abs(now.sy - goal.sy) > 0.01) break;
            }
        }
        await rec.play(0.3);
        await mouseHeld(rig, false);
        await rec.play(0.5);
    }
    await rec.play(0.5);
    await rec.close();
    const seconds = rec.n / FPS;
    await rig.close();
    finish(raw, 'gather', [720, 405, W / 2 - 360, H / 2 - 230], seconds);
}

// Fuel: aboard, landed, hold F: the FUEL gauge fills, the carbon goes down.
async function fuel() {
    const rig = await launch({ width: W, height: H, base });
    await setup(rig);
    await rig.call('debugParkAt', -93);
    await rig.wait(2500);
    await rig.eval(() => { Module._debugGive(0, 40); Module._debugSetFuel(20); });
    await rig.wait(800);
    const raw = path.join(tmpDir, 'fuel-raw.mp4');
    const rec = await rig.record(raw, { fps: FPS });
    const keyAt = [300, 112];
    await keyCap(rig, 'F', 'hold', keyAt[0], keyAt[1], false);
    await rec.play(0.8);
    await keyCap(rig, 'F', 'hold', keyAt[0], keyAt[1], true);
    await rig.down('f');
    await rec.play(3.2);
    await rig.up('f');
    await keyCap(rig, 'F', 'hold', keyAt[0], keyAt[1], false);
    await rec.play(1.0);
    await rec.close();
    const seconds = rec.n / FPS;
    await rig.close();
    finish(raw, 'fuel', [480, 270, 0, 0], seconds);
}

// Drill: with Drill beam I built, hold the mouse button on the bare ground
// in front with the beam: it digs a hole, then on down into it.
async function drill() {
    const rig = await launch({ width: W, height: H, base });
    await setup(rig);
    await rig.call('debugParkAt', -93);
    await rig.wait(2500);
    await stepOut(rig);
    await rig.call('debugTeleportAngle', -91.6);     // clear of the ship
    await rig.wait(1500);
    // Where the task line is at that step: landed, fuelled, sold, welcomed (no mark to show).
    await rig.eval(() => { Module._debugSetUpgrade(6, 1); Module._debugProgress(1 | 2 | 4 | 64 | 512, -1); });   // Trade::Cutter, level I
    await rig.wait(400);
    await mouseTo(rig, W / 2 + 60, H / 2 - 60);
    const raw = path.join(tmpDir, 'drill-raw.mp4');
    const rec = await rig.record(raw, { fps: FPS });
    await rec.play(0.8);
    // Down to the ground in front, and hold; then a little deeper.
    const glide = async (x, y, n = 12) => {
        const from = await rig.eval(() => { const c = document.getElementById('rec-cursor'); return [parseFloat(c.style.left), parseFloat(c.style.top)]; });
        for (let i = 1; i <= n; i++) {
            const t = i / n, e = t * t * (3 - 2 * t);
            await mouseTo(rig, from[0] + (x - from[0]) * e, from[1] + (y - from[1]) * e);
            await rec.frame();
        }
    };
    // The ground just in front of the feet, then under them: a hole, and
    // the figure drops into it.
    await glide(W / 2 + 45, H / 2 + 125);
    await mouseHeld(rig, true);
    await rec.play(1.4);
    await glide(W / 2 + 15, H / 2 + 165, 24);
    await rec.play(1.3);
    await mouseHeld(rig, false);
    await rec.play(1.0);
    await rec.close();
    const seconds = rec.n / FPS;
    await rig.close();
    finish(raw, 'drill', [720, 405, W / 2 - 360, H / 2 - 110], seconds);
}

// Blade: in the dark of a cave, take the blade (2): its light opens up
// round you and goes where it points; a cut or two.
async function blade() {
    const rig = await launch({ width: W, height: H, base });
    await setup(rig);
    await rig.call('debugParkAt', -93);
    await rig.wait(2500);
    await stepOut(rig);
    // Past the calcite step (no mark to show), the beam in hand, in the
    // first room of a cave.
    await rig.eval(() => { Module._debugSetUpgrade(6, 1); Module._debugProgress(1 | 2 | 4 | 64 | 256 | 512 | 1024, -1); Module._debugGive(9, 1); });
    await tap(rig, '1');
    await rig.call('debugCaveRoom', 0);
    await rig.wait(2500);
    await mouseTo(rig, W / 2 + 120, H / 2 - 40);
    const raw = path.join(tmpDir, 'blade-raw.mp4');
    const rec = await rig.record(raw, { fps: FPS });
    const keyAt = [W / 2 - 290, H / 2 - 150];
    await rec.play(0.8);
    await keyCap(rig, '2', 'the blade', keyAt[0], keyAt[1], true);
    await rig.down('2'); await rec.play(0.15); await rig.up('2');
    await keyCap(rig, '2', 'the blade', keyAt[0], keyAt[1], false);
    await rec.play(0.9);
    await keyCap(rig, '');
    const glide = async (x, y, n = 18) => {
        const from = await rig.eval(() => { const c = document.getElementById('rec-cursor'); return [parseFloat(c.style.left), parseFloat(c.style.top)]; });
        for (let i = 1; i <= n; i++) {
            const t = i / n, e = t * t * (3 - 2 * t);
            await mouseTo(rig, from[0] + (x - from[0]) * e, from[1] + (y - from[1]) * e);
            await rec.frame();
        }
    };
    // The light goes where the blade points: round to the other side, a
    // cut, and back with another.
    await glide(W / 2 - 140, H / 2 - 20, 26);
    await rec.play(0.3);
    await mouseHeld(rig, true); await rec.play(0.12); await mouseHeld(rig, false);
    await rec.play(0.6);
    await glide(W / 2 + 140, H / 2 + 10, 26);
    await mouseHeld(rig, true); await rec.play(0.12); await mouseHeld(rig, false);
    await rec.play(1.0);
    await rec.close();
    const seconds = rec.n / FPS;
    await rig.close();
    finish(raw, 'blade', [720, 405, W / 2 - 360, H / 2 - 165], seconds);
}

if (!only || only === 'walk') await walk();
if (!only || only === 'jump') await jump();
if (!only || only === 'jet') await jet();
if (!only || only === 'gather') await gather();
if (!only || only === 'fuel') await fuel();
if (!only || only === 'drill') await drill();
if (!only || only === 'blade') await blade();
