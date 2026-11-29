#!/usr/bin/env python3
"""Design the galaxy: where the 999,998 star systems sit on the map.

Writes src/world/galaxy_table.inc: how many stars are in each 4 x 4 light-year
cell of a 1200 x 1200 ly map (a 300 x 300 table of bytes), plus where seed 1
is. src/world/galaxy.cpp places each cell's stars inside it and numbers them,
so the table IS the galaxy: change it and every star moves. It is generated
once and committed, never computed at run time, so every player (and every
future build) has exactly the same map.

    tools/galaxy_build.sh [preview.png]      (runs this, then checks the result)

The density is a picture built from parts: a barred spiral (disc, bar, two
main arms and two faint ones, dust lanes on the arms' inner edges, star
clusters along them), a thin halo with globular clusters, and two companion
galaxies joined to it by faint streams of stars.

How thick the streams are decides which star drive gets across them
(tools/galaxy_check.cpp measures it): the stream to the Cloud is too thin for
3 light years and fine for 6; the one to the Ember needs 12. The halo is
drive III country too.
"""
import os
import math
import sys
import numpy as np

SEEDS = 999998
SIZE = 1200          # light years across
CELL = 4             # light years per cell
N = SIZE // CELL     # cells across
SUB = 4              # density samples per cell, each way
MAX_COUNT = 250

rng = np.random.default_rng(20261128)


def smoothstep(a, b, x):
    t = np.clip((x - a) / (b - a), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def value_noise(x, y, seed):
    """Smooth noise in -1..1, one octave, on a lattice of spacing 1."""
    xi = np.floor(x).astype(np.int64)
    yi = np.floor(y).astype(np.int64)
    xf = x - xi
    yf = y - yi

    def h(a, b):
        v = (a * 374761393 + b * 668265263 + seed * 2147483647) & 0xFFFFFFFF
        v = (v ^ (v >> 13)) * 1274126177 & 0xFFFFFFFF
        v = v ^ (v >> 16)
        return (v & 0xFFFF) / 32767.5 - 1.0

    u = xf * xf * (3 - 2 * xf)
    v = yf * yf * (3 - 2 * yf)
    a = h(xi, yi) * (1 - u) + h(xi + 1, yi) * u
    b = h(xi, yi + 1) * (1 - u) + h(xi + 1, yi + 1) * u
    return a * (1 - v) + b * v


def fbm(x, y, seed, octaves=4):
    out = np.zeros_like(x)
    amp, total = 1.0, 0.0
    for o in range(octaves):
        out += amp * value_noise(x * (2 ** o), y * (2 ** o), seed + o * 17)
        total += amp
        amp *= 0.5
    return out / total


# ---- The map, sampled SUB x SUB times per cell --------------------------------
step = CELL / SUB
coords = (np.arange(N * SUB) + 0.5) * step
X, Y = np.meshgrid(coords, coords)

# ---- The home galaxy: a barred spiral ------------------------------------------
GX, GY = 560.0, 640.0            # its centre
TILT = math.radians(-24.0)       # the long axis of its slightly oval disc
OVAL = 0.90
PITCH = math.radians(16.5)       # how tightly the arms wind
BAR_ANGLE = math.radians(32.0)
DISC_H = 150.0                   # the disc's scale length
EDGE0, EDGE1 = 420.0, 505.0      # where the disc fades out

dx, dy = X - GX, Y - GY
ct, st = math.cos(TILT), math.sin(TILT)
px = dx * ct + dy * st
py = (-dx * st + dy * ct) / OVAL
R = np.sqrt(px * px + py * py) + 1e-6
TH = np.arctan2(py, px)

# Mottling, so nothing is perfectly smooth.
mottle = np.exp(0.38 * fbm(X / 46.0, Y / 46.0, 11) + 0.22 * fbm(X / 13.0, Y / 13.0, 23))

disc = np.exp(-R / DISC_H)

# The bar, and the bulge round it.
bx = px * math.cos(BAR_ANGLE) + py * math.sin(BAR_ANGLE)
by = -px * math.sin(BAR_ANGLE) + py * math.cos(BAR_ANGLE)
bar = np.exp(-(bx / 74.0) ** 2 - (by / 24.0) ** 2)
bulge = np.exp(-(R / 34.0) ** 2)

# Arms: logarithmic spirals leaving the ends of the bar. psi = 0 on an arm's ridge.
wind = np.log(R / 60.0) / math.tan(PITCH)
psi = 2.0 * (TH - BAR_ANGLE) - 2.0 * wind


def ridge(phase, kappa):
    """A von Mises bump along the phase, with mean 1 round the circle."""
    return np.exp(kappa * (np.cos(phase) - 1.0)) / (np.i0(kappa) * math.exp(-kappa))


main_arms = ridge(psi, 2.6)
faint_arms = ridge(psi + math.pi * 0.92, 3.4)        # two thinner ones between them
# Wobble the arms a little so they are not drawn with a compass.
wobble = 0.55 * fbm(X / 150.0, Y / 150.0, 5, 3)
main_arms = ridge(psi + wobble, 2.6)
faint_arms = ridge(psi + math.pi * 0.92 + 1.3 * wobble, 3.4)
arm_mix = 0.74 * main_arms + 0.26 * faint_arms
# The disc has no clean rim: the arms trail on outward, the gaps between them
# give out sooner, and all of it unevenly.
edge = EDGE0 - 55.0 + 85.0 * np.clip(main_arms / 2.6, 0.0, 1.0) + 34.0 * fbm(X / 120.0, Y / 120.0, 41, 3)
disc *= 1.0 - smoothstep(edge, edge + (EDGE1 - EDGE0), R)
arm_strength = 0.88 * smoothstep(48.0, 120.0, R)
arms = (1.0 - arm_strength) + arm_strength * arm_mix

# Dust lanes on the inner edge of the main arms: a thin dark line.
lane = np.exp(-((np.angle(np.exp(1j * (psi + wobble - 0.62)))) / 0.20) ** 2)
dust = 1.0 - 0.50 * lane * smoothstep(55.0, 110.0, R) * (1.0 - smoothstep(330.0, 430.0, R))
# ...and two curving along the bar.
bar_lane = np.exp(-((by - 9.0 * np.sign(bx)) / 4.5) ** 2) * np.exp(-(bx / 62.0) ** 2)
dust *= 1.0 - 0.35 * bar_lane

spiral = disc * arms * dust * mottle

# Star clusters strung along the main arms (the bright knots).
knots = np.zeros_like(X)
knot_list = []
for i in range(64):
    r = rng.uniform(95.0, 430.0)
    arm = rng.integers(0, 2)
    # On the ridge: psi = 0 (or 2 pi for the other arm), just outside the lane.
    th = BAR_ANGLE + math.log(r / 60.0) / math.tan(PITCH) + arm * math.pi + rng.normal(0.10, 0.09)
    kx = GX + (r * math.cos(th)) * ct - (r * math.sin(th) * OVAL) * st
    ky = GY + (r * math.cos(th)) * st + (r * math.sin(th) * OVAL) * ct
    size = rng.uniform(4.0, 9.5)
    peak = rng.uniform(1.4, 3.6) * math.exp(-r / 420.0)
    knot_list.append((kx, ky, size, peak))
    knots += peak * np.exp(-((X - kx) ** 2 + (Y - ky) ** 2) / (size * size))

# The halo: a thin scatter of old stars round the disc, and globular clusters.
halo = 0.040 * (1.0 - smoothstep(455.0, 500.0, R))
globs = np.zeros_like(X)
for i in range(16):
    r = rng.uniform(250.0, 462.0)         # inside the halo, or nothing could reach them
    th = rng.uniform(0, 2 * math.pi)
    gx2, gy2 = GX + r * math.cos(th), GY + r * math.sin(th)
    if not (30 < gx2 < SIZE - 30 and 30 < gy2 < SIZE - 30):
        continue
    size = rng.uniform(4.5, 7.0)
    globs += rng.uniform(3.0, 5.5) * np.exp(-((X - gx2) ** 2 + (Y - gy2) ** 2) / (size * size))

# ---- Two companions --------------------------------------------------------------
# The Cloud: a ragged dwarf galaxy, upper right.
CX, CY = 1035.0, 205.0
ca = math.radians(38.0)
cxp = (X - CX) * math.cos(ca) + (Y - CY) * math.sin(ca)
cyp = -(X - CX) * math.sin(ca) + (Y - CY) * math.cos(ca)
cloud = 2.6 * np.exp(-(cxp / 78.0) ** 2 - (cyp / 44.0) ** 2) * np.exp(0.95 * fbm(X / 30.0, Y / 30.0, 71) + 0.3)
cloud += 1.6 * np.exp(-((cxp + 22.0) / 30.0) ** 2 - ((cyp - 4.0) / 9.0) ** 2)      # its own little bar

# The Ember: a small smooth elliptical, upper left.
EX, EY = 165.0, 175.0
ea = math.radians(-20.0)
exp_ = (X - EX) * math.cos(ea) + (Y - EY) * math.sin(ea)
eyp = -(X - EX) * math.sin(ea) + (Y - EY) * math.cos(ea)
er = np.sqrt((exp_ / 1.25) ** 2 + eyp ** 2)
ember = 5.2 * np.exp(-(er / 9.0)) * 0.55 + 2.2 * np.exp(-(er / 34.0) ** 2)


def stream(p0, p1, p2, width, peak):
    """A faint band of stars along a curve (a quadratic Bezier)."""
    out = np.zeros_like(X)
    d2 = np.full_like(X, 1e18)
    for t in np.linspace(0.0, 1.0, 160):
        bx_ = (1 - t) ** 2 * p0[0] + 2 * (1 - t) * t * p1[0] + t * t * p2[0]
        by_ = (1 - t) ** 2 * p0[1] + 2 * (1 - t) * t * p1[1] + t * t * p2[1]
        d2 = np.minimum(d2, (X - bx_) ** 2 + (Y - by_) ** 2)
    out = peak * np.exp(-d2 / (width * width))
    return out * np.exp(0.5 * fbm(X / 24.0, Y / 24.0, 91))


# Streams of stars pulled out between the galaxies: the ways across.
bridge = stream((905.0, 520.0), (1010.0, 430.0), (1005.0, 265.0), 17.0, 0.085)
tail = stream((265.0, 420.0), (150.0, 330.0), (160.0, 215.0), 30.0, 0.034)

rho_guess = 8.5          # about what the spiral's scale comes out as, below
fixed = knots + halo + globs + cloud + ember + bridge + tail
# No faint fringes: a part of the sky with next to nothing in it has nothing in
# it (a lone star far from any other could never be reached).
fixed[fixed + rho_guess * spiral < 0.016] = 0.0
spiral[fixed + rho_guess * spiral < 0.016] = 0.0
core = 5.4 * bulge + 4.2 * bar * (1.0 - 0.6 * bulge)


def to_cells(field):
    return field.reshape(N, SUB, N, SUB).mean(axis=(1, 3))


# ---- Scale the spiral so the whole map holds exactly SEEDS stars -----------------
fixed_c = to_cells(fixed + core) * CELL * CELL
spiral_c = to_cells(spiral) * CELL * CELL
# A fixed threshold per cell turns the expected number into a whole one
# (dithering): the same picture, in stars.
thr = rng.random((N, N))
# Cells left empty because the stars in them could not be reached
# (tools/galaxy_build.sh finds them).
prune = np.zeros(N * N, dtype=bool)
if os.path.exists('tools/galaxy_prune.txt'):
    for line in open('tools/galaxy_prune.txt'):
        if line.strip():
            prune[int(line)] = True
prune = prune.reshape(N, N)


def counts_for(scale):
    c = np.minimum(np.floor(fixed_c + scale * spiral_c + thr), MAX_COUNT).astype(np.int64)
    c[prune] = 0
    return c


lo, hi = 0.0, 60.0
for _ in range(60):
    mid = (lo + hi) / 2
    if counts_for(mid).sum() < SEEDS:
        lo = mid
    else:
        hi = mid
counts = counts_for(hi)
extra = int(counts.sum() - SEEDS)
# The last few: take them from the fullest cells (nobody will miss one there).
order = np.argsort(-counts, axis=None)
i = 0
while extra > 0:
    counts.flat[order[i % order.size]] -= 1
    extra -= 1
    i += 1
assert counts.sum() == SEEDS and counts.min() >= 0 and counts.max() <= 255
rho0 = hi
print(f'disc density at the centre {rho0:.2f} /ly^2; fullest cell {counts.max()}; empty cells {(counts == 0).sum()} of {N * N}')

# ---- Where everyone starts: in a main arm, about 290 ly out ----------------------
best, best_cost = None, 1e18
want = 1.15 * CELL * CELL           # about 1.15 stars per square light year
for arm in (0,):
    for r in np.arange(265.0, 320.0, 2.0):
        th = BAR_ANGLE + math.log(r / 60.0) / math.tan(PITCH) + arm * math.pi + 0.28
        sx = GX + (r * math.cos(th)) * ct - (r * math.sin(th) * OVAL) * st
        sy = GY + (r * math.cos(th)) * st + (r * math.sin(th) * OVAL) * ct
        cxi, cyi = int(sx // CELL), int(sy // CELL)
        if not (2 <= cxi < N - 2 and 2 <= cyi < N - 2):
            continue
        near = counts[cyi - 1:cyi + 2, cxi - 1:cxi + 2].mean()
        cost = abs(near - want) + abs(counts[cyi, cxi] - want) * 0.5
        if cost < best_cost and counts[cyi, cxi] > 0:
            best, best_cost = (cxi, cyi), cost
start_cell = best[1] * N + best[0]
start_k = int(counts.flat[:start_cell].sum())
print(f'start cell {best} ({counts[best[1], best[0]]} stars there), '
      f'{math.hypot(best[0] * CELL - GX, best[1] * CELL - GY):.0f} ly from the core')

# ---- Write the table ---------------------------------------------------------------
with open('src/world/galaxy_table.inc', 'w') as f:
    f.write('// Generated by tools/galaxy_gen.py. Do not edit: this table is the galaxy, and\n')
    f.write('// every star moves if it changes. See src/world/galaxy.cpp.\n')
    f.write(f'constexpr int TABLE_N = {N};                 // cells across the map, each way\n')
    f.write(f'constexpr unsigned int START_K = {start_k};   // seed 1 is star number START_K, counting cell by cell\n')
    f.write(f'constexpr float CORE_X = {GX:.1f}f, CORE_Y = {GY:.1f}f;   // the home galaxy\'s centre, in light years\n')
    f.write(f'const unsigned char kCounts[TABLE_N * TABLE_N] = {{\n')
    flat = counts.flatten()
    for row in range(0, flat.size, 30):
        f.write('    ' + ','.join(str(int(v)) for v in flat[row:row + 30]) + ',\n')
    f.write('};\n')
print('wrote src/world/galaxy_table.inc')

# ---- A preview, drawn the way the map draws it --------------------------------------
if len(sys.argv) > 1:
    from PIL import Image
    P = 1200
    dens = counts.astype(np.float64) / (CELL * CELL)
    # Soften the cells (a small Gaussian), then scale up smoothly.
    k = np.exp(-(np.arange(-3, 4) / 1.1) ** 2)
    k /= k.sum()
    dens = np.apply_along_axis(lambda r: np.convolve(r, k, mode='same'), 0, dens)
    dens = np.apply_along_axis(lambda r: np.convolve(r, k, mode='same'), 1, dens)
    img = Image.fromarray(dens.astype(np.float32), mode='F').resize((P, P), Image.BICUBIC)
    d = np.clip(np.asarray(img) - 0.07, 0, None)       # the halo is too thin to glow: it is only its stars
    t = np.clip(np.log1p(2.0 * d) / math.log1p(2.0 * 15.6), 0.0, 1.0)      # shell.html: the same curve and colours
    stops = [(0.00, (4, 6, 12)), (0.07, (12, 18, 44)), (0.22, (30, 46, 104)), (0.42, (70, 100, 176)),
             (0.62, (138, 166, 226)), (0.80, (214, 222, 244)), (0.92, (250, 238, 214)), (1.00, (255, 232, 180))]
    rgb = np.zeros((P, P, 3))
    for (t0, c0), (t1, c1) in zip(stops, stops[1:]):
        m = (t >= t0) & (t <= t1)
        k = ((t - t0) / (t1 - t0))[m]
        for ch in range(3):
            rgb[..., ch][m] = c0[ch] + (c1[ch] - c0[ch]) * k
    # A sample of the stars themselves, as the map shows when zoomed out.
    prng = np.random.default_rng(7)
    frac = 26000 / SEEDS
    for cy in range(N):
        for cx in range(N):
            n = counts[cy, cx]
            if not n:
                continue
            m = prng.binomial(n, frac)
            for _ in range(m):
                x = int((cx + prng.random()) * CELL * P / SIZE)
                y = int((cy + prng.random()) * CELL * P / SIZE)
                b = prng.random()
                rgb[y, x] = np.minimum(255, rgb[y, x] * 0.4 + np.array([255, 244, 220]) * (0.45 + 0.55 * b))
    Image.fromarray(np.clip(rgb, 0, 255).astype(np.uint8)).save(sys.argv[1])
    print('preview', sys.argv[1])
