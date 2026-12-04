// Visitor multiplayer server, hosted: a Cloudflare Worker + one Durable Object
// per star system. It speaks the same messages as server/server.mjs (see the
// list there); what differs is how it is built:
//
//   - The Worker only routes: a WebSocket to /?seed=N goes to the room (the
//     Durable Object) named N. Every player of a system lands in the same one.
//   - The room uses the WebSocket HIBERNATION API: when nobody has sent
//     anything for a while it is put to sleep and not billed, and the sockets
//     stay open. So nothing can live only in memory: each socket's own facts
//     (id, name, the world it is at) are its "attachment", and the room's
//     clock start and world log are in its SQLite storage.
//   - The WORLD LOG is kept, not just held: the world stays dug after
//     everybody leaves, and through restarts. Changes are written in BATCHES
//     (one row every few seconds, not one per bite of the cutter), since the
//     free plan allows 100,000 rows written a day.
//   - There is no pub/sub here: "everyone at world p" is a walk over the
//     room's sockets.
//
// TRANSMISSIONS (global chat, see server/server.mjs) go to /chat: ONE more
// Durable Object (Chat, named 'global') for everyone on the server, whatever
// system they are in. It keeps the last CHAT_KEEP in its storage.
//
// THE ATLAS (docs/universe.md: names players give worlds) is plain HTTP, at
// /atlas: ONE more Durable Object (Atlas, named 'galaxy') holding every name
// in the galaxy, one row per (seed, body). The rules are in atlas_rules.js.
//   GET  /atlas?seed=N                 -> {names: [{b, n, by, o, at}]}   one system's
//   GET  /atlas?ranges=a-b,c-d,...     -> {names: [{s, b, n, by, o}]}    the stars the map is showing, as runs of seeds
//   GET  /atlas?cells=x0,y0,x1,y1      -> the same, by cells of the first (square) map: only old pages ask
//   POST /atlas  {seed, b, name, by, key, o, gen, sys, old}
//                                      -> {ok: true} | {ok: false, why, n?, by?}
//        why: 'taken' (someone else named it: n, by say what), 'late' (yours,
//        but over a day ago), 'blocked', 'bad', 'slow'
//   POST /atlas  {clear: 1, seed, b, admin}   take a name out (admin = the
//        ATLAS_ADMIN secret: `npx wrangler secret put ATLAS_ADMIN`)
// First name wins; only its namer (who proves it with `key`, kept only as a
// hash; `o` is their public id) may rename it, within a day. A new name is
// announced in the transmissions (Chat.announce). The page posts as
// text/plain, so no CORS preflight is needed; answers carry
// Access-Control-Allow-Origin: *.
//
// Free-plan budget (Durable Objects on the SQLite backend): 100,000 requests a
// day, where a WebSocket connect is one and incoming messages count 20 to one
// (outgoing are free); 13,000 GB-s of time awake a day (a busy room is awake,
// at 128 MB: ~29 room-hours); 100,000 rows written. Over a limit, it stops
// until 00:00 UTC; nothing is charged.
import { DurableObject } from 'cloudflare:workers';
import { RENAME_MS, NAME_GAP, MAX_BODY, SEEDS, cellOf, parseNaming, parseRanges, sha256 } from './atlas_rules.js';

const MAX_OPS = 500000;      // per room
const MAX_NAME = 20;
const MAX_IN = 256 * 1024;   // largest message accepted
const FLUSH_MS = 3000;       // how long a change may wait before it is written
const BATCH = 2000;          // most changes in one row (~80 KB of text)
const CHAT_MAX = 200;        // characters in a transmission
const CHAT_KEEP = 50;        // recent ones kept and handed to a newcomer
const CHAT_GAP = 1200;       // ms between one sender's messages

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

// A player's state as it goes on to the others at their world, with their
// creatures (e) and their cuts on others' (h), numbers only (see
// server/server.mjs). Not logged.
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

const CORS = { 'Access-Control-Allow-Origin': '*', 'Access-Control-Allow-Methods': 'GET, POST, OPTIONS',
               'Access-Control-Allow-Headers': 'Content-Type' };
function json(body, status = 200, extra = {}) {
    return new Response(JSON.stringify(body), { status, headers: { 'Content-Type': 'application/json', ...CORS, ...extra } });
}

export default {
    async fetch(request, env) {
        if (new URL(request.url).pathname === '/atlas') {
            if (request.method === 'OPTIONS') return new Response(null, { status: 204, headers: CORS });
            return env.ATLAS.get(env.ATLAS.idFromName('galaxy')).fetch(request);
        }
        if ((request.headers.get('Upgrade') || '').toLowerCase() !== 'websocket')
            return new Response('Visitor multiplayer server: connect with a WebSocket.\n');
        if (new URL(request.url).pathname === '/chat')
            return env.CHAT.get(env.CHAT.idFromName('global')).fetch(request);
        const seed = Number(new URL(request.url).searchParams.get('seed')) >>> 0;
        if (!seed) return new Response('Which system? Connect to /?seed=N.\n', { status: 400 });
        return env.ROOMS.get(env.ROOMS.idFromName(String(seed))).fetch(request);
    },
};

export class Room extends DurableObject {
    constructor(ctx, env) {
        super(ctx, env);
        this.sql = ctx.storage.sql;
        this.sql.exec('CREATE TABLE IF NOT EXISTS meta (k TEXT PRIMARY KEY, v INTEGER)');
        // One row per batch of changes: n of them, as the JSON text of
        // [[time, kind, ...], ...]. The text goes out to joiners as it is.
        this.sql.exec('CREATE TABLE IF NOT EXISTS ops (n INTEGER, ops TEXT)');
        this.start = this.meta('start');
        if (this.start === null) { this.start = Date.now(); this.setMeta('start', this.start); }
        this.batches = null;     // the stored log, loaded when first needed
        this.count = 0;
        this.pending = [];       // changes not written yet
        this.flushTimer = null;
    }

    meta(k) {
        const rows = this.sql.exec('SELECT v FROM meta WHERE k = ?', k).toArray();
        return rows.length ? rows[0].v : null;
    }
    setMeta(k, v) { this.sql.exec('INSERT OR REPLACE INTO meta (k, v) VALUES (?, ?)', k, v); }
    clock() { return Date.now() - this.start; }

    load() {
        if (this.batches) return;
        this.batches = [];
        this.count = 0;
        for (const row of this.sql.exec('SELECT n, ops FROM ops ORDER BY rowid')) {
            this.batches.push(row.ops);
            this.count += row.n;
        }
    }

    // Write what is waiting, a batch per row. The pending timer also keeps the
    // room awake until then, so nothing is lost to hibernation.
    flush() {
        if (this.flushTimer) { clearTimeout(this.flushTimer); this.flushTimer = null; }
        while (this.pending.length) {
            const part = this.pending.splice(0, BATCH);
            const text = JSON.stringify(part);
            this.sql.exec('INSERT INTO ops (n, ops) VALUES (?, ?)', part.length, text);
            this.batches.push(text);
        }
    }

    // The players: every open socket that has joined, with its attachment.
    players() {
        const out = [];
        for (const ws of this.ctx.getWebSockets()) {
            if (ws.readyState !== 1) continue;
            const u = ws.deserializeAttachment();
            if (u && u.joined) out.push({ ws, u });
        }
        return out;
    }
    roster(list = this.players()) {
        return JSON.stringify({ t: 'roster', players: list.map(({ u }) => ({ id: u.id, name: u.name, p: u.planet, hue: u.hue })) });
    }
    static send(ws, text) { try { ws.send(text); } catch (e) { /* closing */ } }

    async fetch(request) {
        // Which layout of the worlds the page builds (shell.html: WORLD_GEN).
        // The log names things by their place in what the page generated
        // (a cave formation by its index), so it is only good for the layout
        // it was written under. A page with a newer layout starts the log
        // afresh; one with an older layout (a stale cached page) is turned
        // away, as what it would write means nothing to the rest.
        const gen = Math.max(1, Number(new URL(request.url).searchParams.get('world')) | 0);
        const have = this.meta('world') || 1;
        if (gen < have) return new Response('This page is out of date: reload it.\n', { status: 409 });
        if (gen > have) {
            if (this.flushTimer) { clearTimeout(this.flushTimer); this.flushTimer = null; }
            this.sql.exec('DELETE FROM ops');
            this.batches = [];
            this.count = 0;
            this.pending = [];
            this.setMeta('world', gen);
            // (Anyone still here is on the older layout: their page is stale.)
            for (const ws of this.ctx.getWebSockets()) { try { ws.close(1012, 'The worlds have changed: reload.'); } catch (e) { /* gone */ } }
        }
        const [client, server] = Object.values(new WebSocketPair());
        const id = (this.meta('next') || 1);
        this.setMeta('next', id + 1);
        this.ctx.acceptWebSocket(server);
        server.serializeAttachment({ id, name: '', planet: -1, joined: false });
        return new Response(null, { status: 101, webSocket: client });
    }

    async webSocketMessage(ws, data) {
        if (typeof data !== 'string' || data.length > MAX_IN) return;
        let m;
        try { m = JSON.parse(data); } catch (e) { return; }
        if (!m || typeof m !== 'object') return;
        const u = ws.deserializeAttachment();
        if (m.t === 'join') {
            if (u.joined) return;
            u.name = String(m.name || 'Visitor').replace(/[^\w .'-]/g, '').slice(0, MAX_NAME) || 'Visitor';
            u.hue = pickHue(m.hue, this.players().map((q) => q.u.hue));
            u.joined = true;
            ws.serializeAttachment(u);
            // The log goes out as it is stored: the welcome says how many
            // batches follow, then one message per batch.
            this.load();
            const logs = this.batches.length + (this.pending.length ? 1 : 0);
            Room.send(ws, JSON.stringify({ t: 'welcome', id: u.id, hue: u.hue, clock: this.clock(), ops: [], logs }));
            for (const text of this.batches) Room.send(ws, '{"t":"log","ops":' + text + '}');
            if (this.pending.length) Room.send(ws, JSON.stringify({ t: 'log', ops: this.pending }));
            const list = this.players();
            const r = this.roster(list);
            for (const p of list) Room.send(p.ws, r);
            return;
        }
        if (!u.joined) return;
        switch (m.t) {
            case 's': {
                const p = m.p | 0;
                let list = null;
                if (p !== u.planet) {
                    list = this.players();
                    const bye = JSON.stringify({ t: 'bye', id: u.id });
                    for (const q of list) if (q.u.id !== u.id && q.u.planet === u.planet && u.planet >= 0) Room.send(q.ws, bye);
                    u.planet = p;
                    ws.serializeAttachment(u);
                    for (const q of list) if (q.u.id === u.id) q.u.planet = p;
                    const r = this.roster(list);
                    for (const q of list) Room.send(q.ws, r);
                }
                if (Array.isArray(m.d) && m.d.length <= 64) {
                    const text = JSON.stringify(stateOut(u.id, p, m));
                    for (const q of list || this.players()) if (q.u.id !== u.id && q.u.planet === p) Room.send(q.ws, text);
                }
                // Changes to the world ride along with the state.
                if (Array.isArray(m.o)) this.ops(u, m.o);
                break;
            }
            case 'ops':
                if (Array.isArray(m.o)) this.ops(u, m.o);
                break;
            case 'op':
                this.ops(u, [m.o]);
                break;
            case 'ping':
                Room.send(ws, JSON.stringify({ t: 'pong', c: m.c, s: this.clock() }));
                break;
        }
    }

    // Changes to the world: stamped with the room clock, logged, and sent to
    // everyone in the system.
    ops(u, list) {
        if (list.length > 64) return;
        this.load();
        let everyone = null;
        for (const o of list) {
            if (!Array.isArray(o) || !o.length || o.length > 16) continue;
            const op = [this.clock(), ...o.map((x) => (Number.isFinite(+x) ? +x : 0))];
            if (this.count < MAX_OPS) {
                this.pending.push(op);
                this.count++;
            }
            everyone = everyone || this.players();
            const text = JSON.stringify({ t: 'op', o: op, id: u.id });
            for (const q of everyone) if (q.u.id !== u.id) Room.send(q.ws, text);
        }
        if (this.pending.length >= BATCH) this.flush();
        else if (this.pending.length && !this.flushTimer) this.flushTimer = setTimeout(() => this.flush(), FLUSH_MS);
    }

    left(ws) {
        const u = ws.deserializeAttachment();
        if (!u || !u.joined) return;
        u.joined = false;
        ws.serializeAttachment(u);
        const list = this.players().filter((q) => q.u.id !== u.id);
        const bye = JSON.stringify({ t: 'bye', id: u.id });
        for (const q of list) if (q.u.planet === u.planet && u.planet >= 0) Room.send(q.ws, bye);
        const r = this.roster(list);
        for (const q of list) Room.send(q.ws, r);
        if (!list.length && this.pending.length) this.flush();
    }
    async webSocketClose(ws, code, reason) {
        this.left(ws);
        try { ws.close(code, reason); } catch (e) { /* already closed */ }
    }
    async webSocketError(ws) { this.left(ws); }
}

// Transmissions: one room for everyone. Hibernates like the systems' rooms;
// each socket's attachment is when it last spoke (the rate limit).
export class Chat extends DurableObject {
    constructor(ctx, env) {
        super(ctx, env);
        this.sql = ctx.storage.sql;
        this.sql.exec('CREATE TABLE IF NOT EXISTS msgs (json TEXT)');
    }

    async fetch(request) {
        const [client, server] = Object.values(new WebSocketPair());
        this.ctx.acceptWebSocket(server);
        server.serializeAttachment({ last: 0 });
        return new Response(null, { status: 101, webSocket: client });
    }

    recent() {
        const rows = this.sql.exec('SELECT json FROM msgs ORDER BY rowid DESC LIMIT ?', CHAT_KEEP).toArray();
        return rows.reverse().map((r) => JSON.parse(r.json));
    }

    // A world named (the Atlas): kept with the transmissions and sent to all.
    async announce(msg) {
        const text = JSON.stringify(msg);
        this.sql.exec('INSERT INTO msgs (json) VALUES (?)', text);
        this.sql.exec('DELETE FROM msgs WHERE rowid <= (SELECT MAX(rowid) FROM msgs) - ?', CHAT_KEEP);
        for (const q of this.ctx.getWebSockets()) if (q.readyState === 1) Room.send(q, text);
    }

    async webSocketMessage(ws, data) {
        if (typeof data !== 'string' || data.length > 4096) return;
        let m;
        try { m = JSON.parse(data); } catch (e) { return; }
        if (!m || typeof m !== 'object') return;
        if (m.t === 'hello') { Room.send(ws, JSON.stringify({ t: 'hist', msgs: this.recent() })); return; }
        if (m.t !== 'say') return;
        const u = ws.deserializeAttachment() || { last: 0 };
        if (Date.now() - u.last < CHAT_GAP) { Room.send(ws, JSON.stringify({ t: 'slow' })); return; }
        const msg = chatMessage(m);
        if (!msg) return;
        u.last = msg.at;
        ws.serializeAttachment(u);
        const text = JSON.stringify(msg);
        this.sql.exec('INSERT INTO msgs (json) VALUES (?)', text);
        this.sql.exec('DELETE FROM msgs WHERE rowid <= (SELECT MAX(rowid) FROM msgs) - ?', CHAT_KEEP);
        for (const q of this.ctx.getWebSockets()) if (q.readyState === 1) Room.send(q, text);
    }
    async webSocketClose(ws, code, reason) { try { ws.close(code, reason); } catch (e) { /* already closed */ } }
    async webSocketError(ws) {}
}

// The Atlas: every name players have given, galaxy-wide (see the top of this
// file and atlas_rules.js). Plain HTTP, no sockets.
export class Atlas extends DurableObject {
    constructor(ctx, env) {
        super(ctx, env);
        this.env = env;
        this.sql = ctx.storage.sql;
        this.sql.exec(`CREATE TABLE IF NOT EXISTS names (
            seed INTEGER, b INTEGER, name TEXT, by TEXT, o TEXT, owner TEXT, at INTEGER, cx INTEGER, cy INTEGER,
            PRIMARY KEY (seed, b))`);
        this.sql.exec('CREATE INDEX IF NOT EXISTS names_cell ON names (cy, cx)');
        this.last = new Map();    // owner hash -> when they last named something (the rate limit)
    }

    async fetch(request) {
        const url = new URL(request.url);
        if (request.method === 'GET') {
            const seed = Number(url.searchParams.get('seed')) >>> 0;
            if (seed >= 1 && seed <= SEEDS) {
                const rows = this.sql.exec('SELECT b, name, by, o, at FROM names WHERE seed = ?', seed).toArray();
                return json({ names: rows.map((r) => ({ b: r.b, n: r.name, by: r.by, o: r.o, at: r.at })) });
            }
            if (url.searchParams.has('ranges')) {
                const runs = parseRanges(url.searchParams.get('ranges'));
                if (!runs) return json({ error: 'ranges=a-b,c-d,...' }, 400);
                const names = [];
                for (const [a, b] of runs) {
                    if (names.length >= 4000) break;
                    for (const r of this.sql.exec('SELECT seed, b, name, by, o FROM names WHERE seed BETWEEN ? AND ? LIMIT 1000', a, b))
                        names.push({ s: r.seed, b: r.b, n: r.name, by: r.by, o: r.o });
                }
                return json({ names }, 200, { 'Cache-Control': 'public, max-age=20' });
            }
            const c = String(url.searchParams.get('cells') || '').split(',').map(Number);
            if (c.length === 4 && c.every(Number.isInteger) && c[2] >= c[0] && c[3] >= c[1] &&
                c[2] - c[0] < 128 && c[3] - c[1] < 128) {
                const rows = this.sql.exec('SELECT seed, b, name, by, o FROM names WHERE cy BETWEEN ? AND ? AND cx BETWEEN ? AND ? LIMIT 4000',
                                           c[1], c[3], c[0], c[2]).toArray();
                return json({ names: rows.map((r) => ({ s: r.seed, b: r.b, n: r.name, by: r.by, o: r.o })) },
                            200, { 'Cache-Control': 'public, max-age=20' });
            }
            return json({ error: 'which names? ?seed=N or ?ranges=a-b,c-d' }, 400);
        }
        if (request.method !== 'POST') return json({ error: 'GET or POST' }, 405);
        const text = await request.text();
        if (text.length > 2048) return json({ ok: false, why: 'bad' }, 413);
        let m;
        try { m = JSON.parse(text); } catch (e) { return json({ ok: false, why: 'bad' }, 400); }
        if (!m || typeof m !== 'object') return json({ ok: false, why: 'bad' }, 400);

        if (m.clear) {
            const seed = Number(m.seed) >>> 0, b = Number(m.b);
            const admin = this.env.ATLAS_ADMIN;
            if (!admin || m.admin !== admin) return json({ ok: false, why: 'denied' }, 403);
            if (!(seed >= 1 && seed <= SEEDS) || !Number.isInteger(b) || b < 0 || b > MAX_BODY) return json({ ok: false, why: 'bad' }, 400);
            this.sql.exec('DELETE FROM names WHERE seed = ? AND b = ?', seed, b);
            return json({ ok: true });
        }

        const q = parseNaming(m);
        if (q.why) return json({ ok: false, why: q.why });
        const owner = await sha256(q.key);
        const now = Date.now();
        if (now - (this.last.get(owner) || 0) < NAME_GAP) return json({ ok: false, why: 'slow' });
        const was = this.sql.exec('SELECT name, by, owner, at FROM names WHERE seed = ? AND b = ?', q.seed, q.b).toArray()[0];
        if (was && was.owner !== owner) return json({ ok: false, why: 'taken', n: was.name, by: was.by });
        if (was && now - was.at > RENAME_MS) return json({ ok: false, why: 'late', n: was.name, by: was.by });
        if (was && was.name === q.name) return json({ ok: true });
        this.last.set(owner, now);
        const { x, y } = cellOf(q.seed);
        // A rename keeps the time of the first naming: the day runs from then.
        this.sql.exec('INSERT OR REPLACE INTO names (seed, b, name, by, o, owner, at, cx, cy) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)',
                      q.seed, q.b, q.name, q.by, q.o, owner, was ? was.at : now, x, y);
        const msg = { t: 'named', seed: q.seed, b: q.b, n: q.name, by: q.by, o: q.o, old: was ? was.name : '', gen: q.gen, sys: q.sys, at: now };
        try { await this.env.CHAT.get(this.env.CHAT.idFromName('global')).announce(msg); } catch (e) { /* the name stands anyway */ }
        return json({ ok: true });
    }
}
