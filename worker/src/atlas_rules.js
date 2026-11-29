// The Atlas's rules (docs/universe.md, Stage 5): what a name may be, and where
// a system is on the galaxy map. Shared by the hosted server (index.js: Atlas)
// and the local one (server/server.mjs), so the two never disagree. The page
// checks the same length and characters before it asks (shell.html:
// nameProblem); this is the check that counts.

export const RENAME_MS = 24 * 60 * 60 * 1000;   // the namer may change it this long after naming it
export const NAME_GAP = 3000;                   // ms between one namer's names
export const MAX_BODY = 15;                     // a system has at most 10 bodies (0 = the star)
export const SEEDS = 999998;
export const SIZE = 1000;

// (From the first map, a square grid where a system's seed was its cell. The
// galaxy map asks by runs of seeds now, parseRanges; this still fills the
// table's cx, cy and answers ?cells= for pages loaded before the change.)
export function cellOf(seed) {
    const index = (seed - 1 + 500500) % 1000000;
    return { x: index % SIZE, y: Math.floor(index / SIZE) };
}

// "a-b,c-d,...": runs of seeds (what the map asks names for: the stars it is
// showing). At most 64 runs, 400,000 seeds in all; null if it is not that.
export function parseRanges(text) {
    const parts = String(text || '').split(',');
    if (!parts.length || parts.length > 64) return null;
    const out = [];
    let total = 0;
    for (const p of parts) {
        const m = /^(\d{1,7})-(\d{1,7})$/.exec(p);
        if (!m) return null;
        const a = +m[1], b = +m[2];
        if (a < 1 || b > SEEDS || b < a) return null;
        total += b - a + 1;
        out.push([a, b]);
    }
    return total <= 400000 ? out : null;
}

// A name, tidied: one space between words, none at the ends.
export function cleanName(t) {
    return String(t ?? '').replace(/\s+/g, ' ').trim();
}

// Why a (tidied) name can't be used, or '' if it can: 3 to 20 characters,
// letters, digits, spaces, ' and -, starting with a letter or digit, and
// nothing on the blocklist.
export function nameProblem(t) {
    const n = Array.from(t).length;
    if (n < 3 || n > 20) return 'bad';
    if (!/^[\p{L}\p{N}][\p{L}\p{N} '\-]*$/u.test(t)) return 'bad';
    if (blocked(t)) return 'blocked';
    return '';
}

// A short blocklist. Long words are caught anywhere in the name (spaces and
// look-alike digits taken out first); short ones only as a whole word, so that
// Spica, Dickens or Cumulus are still fine.
const ANYWHERE = ['fuck', 'shit', 'cunt', 'nigg', 'faggot', 'bitch', 'whore', 'rapist', 'hitler', 'retard',
                  'pussy', 'penis', 'vagina', 'porn', 'wank', 'jizz', 'dildo', 'molest'];
const WHOLE = ['fag', 'rape', 'kike', 'spic', 'chink', 'cock', 'dick', 'tits', 'twat', 'cum', 'slut', 'ass',
               'anus', 'nazi', 'kkk', 'sex', 'nude', 'gook', 'coon'];
const LOOKS = { 0: 'o', 1: 'i', 3: 'e', 4: 'a', 5: 's', 7: 't', 8: 'b', '@': 'a', $: 's' };
export function blocked(t) {
    const low = String(t).toLowerCase().replace(/[0134578@$]/g, (c) => LOOKS[c]);
    const squashed = low.replace(/[^\p{L}]/gu, '');
    if (ANYWHERE.some((w) => squashed.includes(w))) return true;
    const words = low.split(/[^\p{L}]+/u).filter(Boolean);
    return words.some((w) => WHOLE.includes(w) || WHOLE.includes(w.replace(/s$/, '')));
}

// Who named it (the player's name, as the chat cleans it), and the labels
// that ride along for the announcement.
export function cleanBy(t) { return String(t || 'Visitor').replace(/[^\w .'-]/g, '').slice(0, 20) || 'Visitor'; }
export function cleanLabel(t) { return String(t || '').replace(/[^\p{L}\p{N} .'-]/gu, '').slice(0, 24); }

// What a request to name something asks for, checked; or { why } if it can't be.
export function parseNaming(m) {
    const seed = Number(m.seed) >>> 0, b = Number(m.b);
    if (!(seed >= 1 && seed <= SEEDS) || !Number.isInteger(b) || b < 0 || b > MAX_BODY) return { why: 'bad' };
    if (typeof m.key !== 'string' || !/^[0-9a-f]{32}$/.test(m.key)) return { why: 'bad' };
    const name = cleanName(m.name);
    const why = nameProblem(name);
    if (why) return { why };
    return {
        seed, b, name, by: cleanBy(m.by), key: m.key,
        o: typeof m.o === 'string' && /^[0-9a-f]{16}$/.test(m.o) ? m.o : '',
        gen: cleanLabel(m.gen), sys: cleanLabel(m.sys),
    };
}

export async function sha256(text) {
    const d = await crypto.subtle.digest('SHA-256', new TextEncoder().encode(text));
    return Array.from(new Uint8Array(d), (x) => x.toString(16).padStart(2, '0')).join('');
}
