// Visitor multiplayer server (uWebSockets.js).
//
// One ROOM per star system (the seed builds the whole system the same way on
// every client, so only what changes needs to travel). A room holds:
//   - a CLOCK: milliseconds since the room opened. Every client puts the
//     planets on their orbits from it, so everyone sees the same sky.
//   - the WORLD LOG: every change anyone has made to the world, in the order
//     the server received it — bites dug out of the rock, plants cut, cave
//     formations and ore mined, trading-post stock. A player who joins late
//     replays it and sees everyone's tunnels.
//   - the PLAYERS, each subscribed to the topic of the world they are at.
//     Position updates go only to that topic: you hear about the players in
//     your vicinity, not the whole system.
// Each player's own progress (credits, equipment, what they carry) stays in
// their own browser; the server does not judge or validate anything yet.
//
// Messages are JSON text frames:
//   client -> server
//     {t:'join', seed, name, hue}            enter a system's room (hue: the
//                                            colour I would like)
//     {t:'s', p, d:[...], o?:[[kind, ...]], e?:[...], h?:[...]}
//                                            my state (p = the world I am at),
//                                            with any changes I made since; e:
//                                            my creatures there (12 numbers
//                                            each, main.cpp Net::Foe), h: my
//                                            cuts on others' ([owner id, key,
//                                            push x, push y] each)
//     {t:'ops', o:[[kind, ...], ...]}        changes to the world
//     {t:'op', o:[kind, ...]}                one change (older clients)
//     {t:'ping', c}                          clock sync
//   server -> client
//     {t:'welcome', id, hue, clock, ops:[[time, kind, ...], ...], logs}
//                                            (hue: my colour, this session)
//     {t:'log', ops:[...]}                   more of the world log: \`logs\` of
//                                            these follow the welcome
//     {t:'s', id, p, d, e?, h?}              a nearby player's state (and
//                                            creatures, and cuts: the one
//                                            whose id is first in a cut is the
//                                            creature's owner)
//     {t:'op', o:[time, kind, ...], id}      someone changed the world
//     {t:'bye', id}                          a player left your vicinity
//     {t:'roster', players:[{id, name, p, hue}]}  who is in the system
//     {t:'pong', c, s}                       clock sync
//
// The client picks the room by ?seed=N in the address too, which is how the
// hosted server (worker/, a Cloudflare Durable Object per system) routes; this
// one goes by the join message.
//
// TRANSMISSIONS (global chat) are a second socket, to /chat: one channel for
// everyone on the server, whatever system they are in. Text only, cleaned and
// capped, one message per CHAT_GAP per socket; the last CHAT_KEEP are handed
// to whoever connects.
//   client -> server   {t:'hello'}                       send me the recent ones
//                      {t:'say', name, hue, from, text}  (from: the sender's star)
//   server -> client   {t:'hist', msgs:[msg, ...]}
//                      {t:'msg', name, hue, from, text, at}
//                      {t:'slow'}                        too fast: not sent
//
// THE ATLAS (the names players give worlds, docs/universe.md) is plain HTTP
// at /atlas, as the hosted server has it (see worker/src/index.js for the
// requests; the rules are shared: worker/src/atlas_rules.js). Here it is kept
// in memory only. A new name goes out on the chat as {t:'named', ...}.
//
// Run: cd server && npm install && npm start   (PORT=9001 by default)
import uWS from 'uWebSockets.js';
import { RENAME_MS, NAME_GAP, MAX_BODY, SEEDS, cellOf, parseNaming, parseRanges, sha256 } from '../worker/src/atlas_rules.js';

const PORT = +(process.env.PORT || 9001);
const MAX_OPS = 500000;          // per room: a few hours of hard digging
const MAX_NAME = 20;

const CHAT_MAX = 200;            // characters in a transmission
const CHAT_KEEP = 50;            // recent ones handed to a newcomer
const CHAT_GAP = 1200;           // ms between one sender's messages

const rooms = new Map();         // seed -> room
const chatLog = [];
let nextId = 1;

function room(seed) {
    let r = rooms.get(seed);
    if (!r) {
        r = { seed, start: Date.now(), ops: [], players: new Map() };
        rooms.set(seed, r);
        console.log(`room ${seed} opened`);
    }
    return r;
}
const clock = (r) => Date.now() - r.start;
const roomTopic = (r) => `r/${r.seed}`;
const planetTopic = (r, p) => `r/${r.seed}/p/${p}`;

// A colour for a player joining (a hue for their ship and suit): the one
// they asked for if nobody on now is within MIN_HUE of it, else the hue
// furthest from everyone's (the nearest to the one asked for, among equals).
const MIN_HUE = 30;
function pickHue(want, taken) {
    want = Number.isFinite(+want) ? ((Math.round(+want) % 360) + 360) % 360 : Math.floor(Math.random() * 360);
    const gap = (a, b) => { const d = Math.abs(a - b) % 360; return Math.min(d, 360 - d); };
    const room = (h) => taken.reduce((m, t) => Math.min(m, gap(h, t)), 360);
    if (room(want) >= MIN_HUE) return want;
    let best = want, bestRoom = -1, bestGap = 0;
    for (let h = 0; h < 360; h++) {
        const r = room(h), g = gap(h, want);
        if (r > bestRoom || (r === bestRoom && g < bestGap)) { best = h; bestRoom = r; bestGap = g; }
    }
    return best;
}

function roster(r) {
    return JSON.stringify({
        t: 'roster',
        players: [...r.players.values()].map((u) => ({ id: u.id, name: u.name, p: u.planet, hue: u.hue })),
    });
}

// A player's state as it goes on to the others at their world: with their
// creatures (e) and their cuts on others' (h), numbers only, if they sent any.
// Not logged: they matter only now.
const MAX_FOE_NUMBERS = 24 * 12;
const MAX_HIT_NUMBERS = 16 * 4;
function numbers(a, most) {
    return Array.isArray(a) && a.length && a.length <= most ? a.map((x) => (Number.isFinite(+x) ? +x : 0)) : null;
}
function stateOut(id, p, m) {
    const out = { t: 's', id, p, d: m.d };
    const e = numbers(m.e, MAX_FOE_NUMBERS), h = numbers(m.h, MAX_HIT_NUMBERS);
    if (e) out.e = e;
    if (h) out.h = h;
    return out;
}

// Changes to the world: stamped with the room clock, logged, and sent to
// everyone in the system (not only the players nearby: it is all theirs to
// walk into later).
function changes(ws, u, r, list) {
    if (list.length > 64) return;
    for (const o of list) {
        if (!Array.isArray(o) || !o.length || o.length > 16) continue;
        const op = [clock(r), ...o.map((x) => (Number.isFinite(+x) ? +x : 0))];
        if (r.ops.length < MAX_OPS) r.ops.push(op);
        ws.publish(roomTopic(r), JSON.stringify({ t: 'op', o: op, id: u.id }));
    }
}

// A transmission, cleaned: no control or invisible/direction characters, one
// line, capped. Null if there is nothing left to send.
function chatMessage(m) {
    const text = String(m.text || '')
        .replace(/[\u0000-\u001f\u007f-\u009f\u200b-\u200f\u2028-\u202e\u2060-\u206f\ufeff]/g, ' ')
        .replace(/\s+/g, ' ').trim().slice(0, CHAT_MAX);
    if (!text) return null;
    const name = String(m.name || 'Visitor').replace(/[^\w .'-]/g, '').slice(0, MAX_NAME) || 'Visitor';
    const from = String(m.from || '').replace(/[^\w .'-]/g, '').slice(0, 24);
    const hue = Number.isFinite(+m.hue) ? ((Math.round(+m.hue) % 360) + 360) % 360 : null;
    return { t: 'msg', name, hue, from, text, at: Date.now() };
}

const app = uWS.App();
app.ws('/chat', {
    maxPayloadLength: 4 * 1024,
    idleTimeout: 120,
    sendPingsAutomatically: true,
    upgrade: (res, req, context) => {
        res.upgrade({ last: 0 }, req.getHeader('sec-websocket-key'), req.getHeader('sec-websocket-protocol'),
            req.getHeader('sec-websocket-extensions'), context);
    },
    open: (ws) => { ws.subscribe('chat'); },
    message: (ws, data) => {
        let m;
        try { m = JSON.parse(Buffer.from(data).toString()); } catch (e) { return; }
        if (!m || typeof m !== 'object') return;
        if (m.t === 'hello') { ws.send(JSON.stringify({ t: 'hist', msgs: chatLog })); return; }
        if (m.t !== 'say') return;
        const u = ws.getUserData();
        if (Date.now() - u.last < CHAT_GAP) { ws.send(JSON.stringify({ t: 'slow' })); return; }
        const msg = chatMessage(m);
        if (!msg) return;
        u.last = msg.at;
        chatLog.push(msg);
        if (chatLog.length > CHAT_KEEP) chatLog.shift();
        app.publish('chat', JSON.stringify(msg));
        console.log(`[chat] ${msg.name}: ${msg.text}`);
    },
});
app.ws('/*', {
    compression: uWS.SHARED_COMPRESSOR,
    maxPayloadLength: 256 * 1024,
    idleTimeout: 60,
    sendPingsAutomatically: true,

    upgrade: (res, req, context) => {
        res.upgrade({ id: nextId++, room: null, name: '', planet: -1 },
            req.getHeader('sec-websocket-key'), req.getHeader('sec-websocket-protocol'),
            req.getHeader('sec-websocket-extensions'), context);
    },

    open: (ws) => {},

    message: (ws, data) => {
        let m;
        try { m = JSON.parse(Buffer.from(data).toString()); } catch (e) { return; }
        const u = ws.getUserData();
        if (m.t === 'join') {
            if (u.room) return;
            const seed = (m.seed >>> 0) || 1;
            // (A page that lays the worlds out differently gets a room of its
            // own: the log names things by where the page generated them.)
            const gen = Math.max(1, m.world | 0);
            const r = room(gen > 1 ? `${seed}/${gen}` : seed);
            u.room = r;
            u.name = String(m.name || 'Visitor').replace(/[^\w .'-]/g, '').slice(0, MAX_NAME) || 'Visitor';
            u.ws = ws;
            u.hue = pickHue(m.hue, [...r.players.values()].map((q) => q.hue));
            r.players.set(u.id, u);
            ws.subscribe(roomTopic(r));
            // The world log can be big: send it with the welcome in one frame.
            ws.send(JSON.stringify({ t: 'welcome', id: u.id, hue: u.hue, clock: clock(r), ops: r.ops, logs: 0 }));
            app.publish(roomTopic(r), roster(r));
            console.log(`${u.name} (#${u.id}) joined room ${seed}: ${r.players.size} playing`);
            return;
        }
        const r = u.room;
        if (!r) return;
        switch (m.t) {
            case 's': {
                // State goes to the world you are at. Moving to another world
                // switches topics, and the old one is told you have gone.
                const p = m.p | 0;
                if (p !== u.planet) {
                    if (u.planet >= 0) {
                        ws.unsubscribe(planetTopic(r, u.planet));
                        app.publish(planetTopic(r, u.planet), JSON.stringify({ t: 'bye', id: u.id }));
                    }
                    u.planet = p;
                    ws.subscribe(planetTopic(r, p));
                    app.publish(roomTopic(r), roster(r));
                }
                if (Array.isArray(m.d) && m.d.length <= 64)
                    ws.publish(planetTopic(r, p), JSON.stringify(stateOut(u.id, p, m)));
                if (Array.isArray(m.o)) changes(ws, u, r, m.o);
                break;
            }
            case 'ops':
                if (Array.isArray(m.o)) changes(ws, u, r, m.o);
                break;
            case 'op':
                changes(ws, u, r, [m.o]);
                break;
            case 'ping':
                ws.send(JSON.stringify({ t: 'pong', c: m.c, s: clock(r) }));
                break;
        }
    },

    close: (ws) => {
        const u = ws.getUserData();
        const r = u.room;
        if (!r) return;
        r.players.delete(u.id);
        if (u.planet >= 0) app.publish(planetTopic(r, u.planet), JSON.stringify({ t: 'bye', id: u.id }));
        app.publish(roomTopic(r), roster(r));
        console.log(`${u.name} (#${u.id}) left room ${r.seed}: ${r.players.size} playing`);
    },
});
// ---- The Atlas -----------------------------------------------------------
const atlas = new Map();         // "seed/b" -> {seed, b, name, by, o, owner, at, x, y}
const lastNamed = new Map();     // owner hash -> when they last named something
function answer(res, body, status = '200 OK') {
    res.cork(() => {
        res.writeStatus(status).writeHeader('Content-Type', 'application/json')
            .writeHeader('Access-Control-Allow-Origin', '*').end(JSON.stringify(body));
    });
}
app.options('/atlas', (res) => {
    res.writeStatus('204 No Content').writeHeader('Access-Control-Allow-Origin', '*')
        .writeHeader('Access-Control-Allow-Methods', 'GET, POST, OPTIONS')
        .writeHeader('Access-Control-Allow-Headers', 'Content-Type').end();
});
app.get('/atlas', (res, req) => {
    const q = new URLSearchParams(req.getQuery() || '');
    const seed = Number(q.get('seed')) >>> 0;
    if (seed >= 1 && seed <= SEEDS) {
        const names = [];
        for (const r of atlas.values()) if (r.seed === seed) names.push({ b: r.b, n: r.name, by: r.by, o: r.o, at: r.at });
        return answer(res, { names });
    }
    if (q.has('ranges')) {
        const runs = parseRanges(q.get('ranges'));
        if (!runs) return answer(res, { error: 'ranges=a-b,c-d,...' }, '400 Bad Request');
        const names = [];
        for (const r of atlas.values())
            if (runs.some(([a, b]) => r.seed >= a && r.seed <= b)) names.push({ s: r.seed, b: r.b, n: r.name, by: r.by, o: r.o });
        return answer(res, { names });
    }
    const c = String(q.get('cells') || '').split(',').map(Number);
    if (c.length === 4 && c.every(Number.isInteger) && c[2] >= c[0] && c[3] >= c[1] && c[2] - c[0] < 128 && c[3] - c[1] < 128) {
        const names = [];
        for (const r of atlas.values())
            if (r.x >= c[0] && r.x <= c[2] && r.y >= c[1] && r.y <= c[3]) names.push({ s: r.seed, b: r.b, n: r.name, by: r.by, o: r.o });
        return answer(res, { names });
    }
    answer(res, { error: 'which names? ?seed=N or ?cells=x0,y0,x1,y1' }, '400 Bad Request');
});
app.post('/atlas', (res) => {
    let aborted = false, buf = '';
    res.onAborted(() => { aborted = true; });
    res.onData(async (chunk, last) => {
        buf += Buffer.from(chunk).toString();
        if (buf.length > 2048) { if (!aborted) answer(res, { ok: false, why: 'bad' }, '413 Payload Too Large'); aborted = true; return; }
        if (!last || aborted) return;
        let m;
        try { m = JSON.parse(buf); } catch (e) { return answer(res, { ok: false, why: 'bad' }, '400 Bad Request'); }
        if (!m || typeof m !== 'object') return answer(res, { ok: false, why: 'bad' }, '400 Bad Request');
        if (m.clear) {
            const admin = process.env.ATLAS_ADMIN;
            if (!admin || m.admin !== admin) return answer(res, { ok: false, why: 'denied' }, '403 Forbidden');
            const b = Number(m.b);
            if (!Number.isInteger(b) || b < 0 || b > MAX_BODY) return answer(res, { ok: false, why: 'bad' });
            atlas.delete(`${Number(m.seed) >>> 0}/${b}`);
            return answer(res, { ok: true });
        }
        const q = parseNaming(m);
        if (q.why) return answer(res, { ok: false, why: q.why });
        const owner = await sha256(q.key);
        if (aborted) return;
        const now = Date.now();
        if (now - (lastNamed.get(owner) || 0) < NAME_GAP) return answer(res, { ok: false, why: 'slow' });
        const k = `${q.seed}/${q.b}`, was = atlas.get(k);
        if (was && was.owner !== owner) return answer(res, { ok: false, why: 'taken', n: was.name, by: was.by });
        if (was && now - was.at > RENAME_MS) return answer(res, { ok: false, why: 'late', n: was.name, by: was.by });
        if (was && was.name === q.name) return answer(res, { ok: true });
        lastNamed.set(owner, now);
        const { x, y } = cellOf(q.seed);
        atlas.set(k, { seed: q.seed, b: q.b, name: q.name, by: q.by, o: q.o, owner, at: was ? was.at : now, x, y });
        const msg = { t: 'named', seed: q.seed, b: q.b, n: q.name, by: q.by, o: q.o, old: was ? was.name : '', gen: q.gen, sys: q.sys, at: now };
        chatLog.push(msg);
        if (chatLog.length > CHAT_KEEP) chatLog.shift();
        app.publish('chat', JSON.stringify(msg));
        console.log(`[atlas] ${q.by} named ${q.seed}/${q.b} ${q.name}`);
        answer(res, { ok: true });
    });
});
app.get('/*', (res) => { res.end('Visitor multiplayer server: connect with a WebSocket.'); });
app.listen(PORT, (token) => {
    if (token) console.log(`Visitor server listening on ws://localhost:${PORT}`);
    else { console.error(`could not listen on port ${PORT}`); process.exit(1); }
});
