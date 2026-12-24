#!/usr/bin/env python3
# logo2mesh.py: turn the Vita GX logo (an RGBA PNG) into an extruded 3D mesh
# for the vgx splash screen, written out as a C header.
# Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
#
# Needs Python 3 with numpy and Pillow. Run from the repository root:
#
#   python3 tools/splash/logo2mesh.py docs/logo-dark.png src/vgx_splash_mesh.h
#
# Steps: split the logo into its white and blue parts by colour, trace each
# part's outline (marching squares), simplify the outlines (Douglas-Peucker),
# fill the faces (ear clipping, holes bridged in), and extrude: a front face,
# a back face and side walls with smoothed normals. Every vertex gets the
# logo's colour sampled just inside the outline, so the white letters and the
# blue gradient survive.
#
# Vertex format (16 bytes): int16 x, y, z, pad (S16N); int8 nx, ny, nz, pad
# (S8N); uint8 r, g, b, a. Positions are scaled so the logo is 2 units wide.

import argparse
import math
import sys

import numpy as np
from PIL import Image


# ---------------------------------------------------------------- tracing

def trace(field, level=0.5):
    """Marching squares over a 2D field. Returns closed loops of (x, y)
    points in pixel units (x right, y down), pixel centres at integers."""
    f = np.pad(field, 1, constant_values=0.0)
    h, w = f.shape
    inside = f >= level
    tl = inside[:-1, :-1]
    tr = inside[:-1, 1:]
    br = inside[1:, 1:]
    bl = inside[1:, :-1]
    case = tl * 8 + tr * 4 + br * 2 + bl * 1
    cells = np.argwhere((case != 0) & (case != 15))

    def cross(a, b):
        return a / (a - b) if a != b else 0.5

    # Edge keys: ('h', i, j) is the edge from (i, j) to (i, j+1),
    # ('v', i, j) the edge from (i, j) to (i+1, j). Point on each edge.
    points = {}

    def ekey(kind, i, j):
        k = (kind, i, j)
        if k not in points:
            if kind == 'h':
                t = cross(f[i, j] - level, f[i, j + 1] - level)
                points[k] = (j + t - 1.0, i - 1.0)
            else:
                t = cross(f[i, j] - level, f[i + 1, j] - level)
                points[k] = (j - 1.0, i + t - 1.0)
        return k

    adj = {}

    def link(a, b):
        adj.setdefault(a, []).append(b)
        adj.setdefault(b, []).append(a)

    for i, j in cells:
        c = int(case[i, j])
        top = ekey('h', i, j)
        bot = ekey('h', i + 1, j)
        lef = ekey('v', i, j)
        rig = ekey('v', i, j + 1)
        if c in (5, 10):
            centre = (f[i, j] + f[i, j + 1] + f[i + 1, j] + f[i + 1, j + 1]) / 4 >= level
            if c == 5:  # tr and bl inside
                if centre:
                    link(top, lef); link(bot, rig)
                else:
                    link(top, rig); link(bot, lef)
            else:       # tl and br inside
                if centre:
                    link(top, rig); link(bot, lef)
                else:
                    link(top, lef); link(bot, rig)
            continue
        table = {
            1: (lef, bot), 14: (lef, bot),
            2: (bot, rig), 13: (bot, rig),
            3: (lef, rig), 12: (lef, rig),
            4: (top, rig), 11: (top, rig),
            6: (top, bot), 9: (top, bot),
            7: (top, lef), 8: (top, lef),
        }
        a, b = table[c]
        link(a, b)

    loops = []
    seen = set()
    for start in adj:
        if start in seen:
            continue
        loop = [start]
        seen.add(start)
        prev, cur = None, start
        while True:
            nbrs = adj[cur]
            nxt = nbrs[0] if nbrs[0] != prev else nbrs[1]
            if len(nbrs) > 2:  # should not happen; pick any unseen
                cand = [n for n in nbrs if n not in seen]
                nxt = cand[0] if cand else start
            if nxt == start:
                break
            if nxt in seen:
                break
            loop.append(nxt)
            seen.add(nxt)
            prev, cur = cur, nxt
        if len(loop) >= 3:
            loops.append(np.array([points[k] for k in loop], dtype=np.float64))
    return loops


def area(p):
    x, y = p[:, 0], p[:, 1]
    return 0.5 * float(np.sum(x * np.roll(y, -1) - np.roll(x, -1) * y))


def dp_open(p, tol):
    if len(p) < 3:
        return p
    a, b = p[0], p[-1]
    d = b - a
    n = math.hypot(d[0], d[1])
    if n == 0:
        dist = np.hypot(p[:, 0] - a[0], p[:, 1] - a[1])
    else:
        dist = np.abs(d[0] * (p[:, 1] - a[1]) - d[1] * (p[:, 0] - a[0])) / n
    k = int(np.argmax(dist))
    if dist[k] <= tol:
        return np.array([a, b])
    left = dp_open(p[:k + 1], tol)
    right = dp_open(p[k:], tol)
    return np.vstack([left[:-1], right])


def simplify(loop, tol):
    # Split the closed loop at its two most distant points.
    i = 0
    d = np.hypot(loop[:, 0] - loop[0, 0], loop[:, 1] - loop[0, 1])
    j = int(np.argmax(d))
    if j == 0:
        return loop
    a = dp_open(loop[i:j + 1], tol)
    b = dp_open(np.vstack([loop[j:], loop[:1]]), tol)
    return np.vstack([a[:-1], b[:-1]])


def point_in(poly, pt):
    x, y = pt
    inside = False
    n = len(poly)
    for k in range(n):
        x1, y1 = poly[k]
        x2, y2 = poly[(k + 1) % n]
        if (y1 > y) != (y2 > y):
            xi = x1 + (y - y1) * (x2 - x1) / (y2 - y1)
            if xi > x:
                inside = not inside
    return inside


# ------------------------------------------------------- triangulation

def tri_area(a, b, c):
    return (b[0] - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (b[1] - a[1])


def in_tri(p, a, b, c):
    return (tri_area(a, b, p) >= 0 and tri_area(b, c, p) >= 0 and
            tri_area(c, a, p) >= 0)


def seg_hit_x(p, a, b):
    """x where the horizontal ray from p to +x crosses segment ab, or None."""
    if (a[1] > p[1]) == (b[1] > p[1]):
        return None
    x = a[0] + (p[1] - a[1]) * (b[0] - a[0]) / (b[1] - a[1])
    return x if x >= p[0] else None


def bridge_holes(outer, holes, pts):
    """outer: CCW index list, holes: CW index lists (y up). Returns one
    index list with each hole joined in by a zero-width bridge."""
    poly = list(outer)
    for hole in sorted(holes, key=lambda h: -max(pts[i][0] for i in h)):
        hi = max(range(len(hole)), key=lambda k: pts[hole[k]][0])
        m = pts[hole[hi]]
        best_x, best_e = None, None
        n = len(poly)
        for k in range(n):
            a, b = pts[poly[k]], pts[poly[(k + 1) % n]]
            x = seg_hit_x(m, a, b)
            if x is not None and (best_x is None or x < best_x):
                best_x, best_e = x, k
        if best_e is None:
            raise RuntimeError('hole not inside outline')
        a_i, b_i = best_e, (best_e + 1) % n
        cand = a_i if pts[poly[a_i]][0] > pts[poly[b_i]][0] else b_i
        hit = (best_x, m[1])
        pc = pts[poly[cand]]
        # Reflex vertices inside triangle (m, hit, pc) block the view;
        # pick the one with the smallest angle to the ray.
        best_ang = None
        for k in range(n):
            q = pts[poly[k]]
            if k == cand:
                continue
            prev_q = pts[poly[k - 1]]
            next_q = pts[poly[(k + 1) % n]]
            if tri_area(prev_q, q, next_q) >= 0:
                continue  # convex
            tri = (m, hit, pc) if tri_area(m, hit, pc) >= 0 else (m, pc, hit)
            if in_tri(q, *tri):
                ang = abs(math.atan2(q[1] - m[1], q[0] - m[0]))
                if best_ang is None or ang < best_ang:
                    best_ang, cand = ang, k
        h = hole[hi:] + hole[:hi]
        poly = poly[:cand + 1] + h + [h[0], poly[cand]] + poly[cand + 1:]
    return poly


def ear_clip(idx, pts):
    """idx: CCW polygon (may hold bridge duplicates). Returns triangles."""
    v = list(idx)
    tris = []
    guard = 0
    while len(v) > 3 and guard < 100000:
        guard += 1
        n = len(v)
        cut = False
        for k in range(n):
            ia, ib, ic = v[k - 1], v[k], v[(k + 1) % n]
            a, b, c = pts[ia], pts[ib], pts[ic]
            if tri_area(a, b, c) <= 1e-12:
                continue
            ok = True
            for q_i in v:
                if q_i in (ia, ib, ic):
                    continue
                q = pts[q_i]
                if (q[0], q[1]) in ((a[0], a[1]), (b[0], b[1]), (c[0], c[1])):
                    continue
                if in_tri(q, a, b, c):
                    ok = False
                    break
            if ok:
                tris.append((ia, ib, ic))
                del v[k]
                cut = True
                break
        if not cut:
            # Degenerate leftovers: drop a zero-area vertex and go on.
            for k in range(n):
                a, b, c = pts[v[k - 1]], pts[v[k]], pts[v[(k + 1) % n]]
                if abs(tri_area(a, b, c)) <= 1e-9:
                    del v[k]
                    cut = True
                    break
            if not cut:
                raise RuntimeError('ear clipping stuck (%d left)' % len(v))
    if len(v) == 3:
        tris.append(tuple(v))
    return tris


# ------------------------------------------------------------- main

def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('png')
    ap.add_argument('out')
    ap.add_argument('--tol', type=float, default=1.1, help='outline tolerance, pixels')
    ap.add_argument('--depth', type=float, default=0.11, help='extrusion depth, logo widths = 2')
    ap.add_argument('--smooth', type=float, default=40.0, help='side normal smoothing angle, degrees')
    ap.add_argument('--obj', help='also write a Wavefront OBJ for checking')
    args = ap.parse_args()

    img = np.asarray(Image.open(args.png).convert('RGBA')).astype(np.float64)
    rgb, alpha = img[..., :3], img[..., 3] / 255.0
    blueness = np.clip((rgb[..., 2] - rgb[..., 0] - 40.0) / 80.0, 0.0, 1.0)
    parts = {
        'white': alpha * (1.0 - blueness),
        'blue': alpha * blueness,
    }
    H, W = alpha.shape
    solid = alpha > 0.85

    def sample(x, y, cls):
        """Average colour of solid pixels of the class near (x, y)."""
        for r in (2, 4, 7, 11):
            x0, x1 = max(0, int(x) - r), min(W, int(x) + r + 1)
            y0, y1 = max(0, int(y) - r), min(H, int(y) + r + 1)
            m = solid[y0:y1, x0:x1]
            if cls == 'blue':
                m = m & (blueness[y0:y1, x0:x1] > 0.6)
            else:
                m = m & (blueness[y0:y1, x0:x1] < 0.4)
            if m.any():
                return rgb[y0:y1, x0:x1][m].mean(axis=0)
        return np.array([255.0, 255.0, 255.0]) if cls == 'white' else np.array([30.0, 140.0, 255.0])

    scale = 2.0 / W
    cx, cy = W / 2.0, H / 2.0

    verts = []   # (x, y, z, nx, ny, nz, r, g, b)
    tris = []
    stats = {'loops': 0, 'holes': 0}

    for cls, field in parts.items():
        loops = [simplify(l, args.tol) for l in trace(field)]
        loops = [l for l in loops if len(l) >= 3 and abs(area(l)) > 12.0]
        # To y-up model space.
        mloops = []
        for l in loops:
            p = np.empty_like(l)
            p[:, 0] = (l[:, 0] - cx) * scale
            p[:, 1] = (cy - l[:, 1]) * scale
            mloops.append(p)
        depth = []
        for a_i, la in enumerate(mloops):
            d = 0
            for b_i, lb in enumerate(mloops):
                if a_i != b_i and point_in(lb, la[0]):
                    d += 1
            depth.append(d)
        outers = [k for k, d in enumerate(depth) if d % 2 == 0]
        holes_of = {k: [] for k in outers}
        for k, d in enumerate(depth):
            if d % 2 == 1:
                parents = [o for o in outers if depth[o] == d - 1 and point_in(mloops[o], mloops[k][0])]
                parent = min(parents, key=lambda o: abs(area(mloops[o])))
                holes_of[parent].append(k)
        for o in outers:
            ring_list = [o] + holes_of[o]
            stats['loops'] += 1
            stats['holes'] += len(holes_of[o])
            # Orient: outer CCW, holes CW (y up).
            rings = []
            for k in ring_list:
                p = mloops[k]
                want_ccw = (k == o)
                if (area(p) > 0) != want_ccw:
                    p = p[::-1].copy()
                rings.append(p)
            # Colours sampled just inside the outline, in image space.
            ring_cols = []
            for p in rings:
                n = len(p)
                cols = []
                for k in range(n):
                    a, b, c = p[k - 1], p[k], p[(k + 1) % n]
                    e1, e2 = b - a, c - b
                    n1 = np.array([e1[1], -e1[0]]); n1 /= np.linalg.norm(n1) + 1e-12
                    n2 = np.array([e2[1], -e2[0]]); n2 /= np.linalg.norm(n2) + 1e-12
                    nn = n1 + n2
                    nn /= np.linalg.norm(nn) + 1e-12
                    inner = b - nn * (3.0 * scale)
                    ix = inner[0] / scale + cx
                    iy = cy - inner[1] / scale
                    cols.append(sample(ix, iy, cls))
                ring_cols.append(cols)
            half = args.depth / 2.0
            # Front and back faces.
            pts = []
            cols = []
            ring_idx = []
            for p, cl in zip(rings, ring_cols):
                ids = []
                for q, col in zip(p, cl):
                    ids.append(len(pts))
                    pts.append((float(q[0]), float(q[1])))
                    cols.append(col)
                ring_idx.append(ids)
            merged = bridge_holes(ring_idx[0], ring_idx[1:], pts)
            face = ear_clip(merged, pts)
            base_f = len(verts)
            for (x, y), col in zip(pts, cols):
                verts.append((x, y, half, 0.0, 0.0, 1.0, *col))
            base_b = len(verts)
            for (x, y), col in zip(pts, cols):
                verts.append((x, y, -half, 0.0, 0.0, -1.0, *col))
            for a, b, c in face:
                tris.append((base_f + a, base_f + b, base_f + c))
                tris.append((base_b + a, base_b + c, base_b + b))
            # Side walls.
            cos_lim = math.cos(math.radians(args.smooth))
            for p, cl in zip(rings, ring_cols):
                n = len(p)
                en = []
                for k in range(n):
                    e = p[(k + 1) % n] - p[k]
                    nn = np.array([e[1], -e[0]])
                    en.append(nn / (np.linalg.norm(nn) + 1e-12))
                # Per corner: smooth if the two edges' normals are close.
                corner = []
                for k in range(n):
                    a, b = en[k - 1], en[k]
                    if float(np.dot(a, b)) >= cos_lim:
                        s = a + b
                        s /= np.linalg.norm(s) + 1e-12
                        corner.append((s, s))
                    else:
                        corner.append((a, b))  # (normal for edge k-1, for edge k)
                cache = {}

                def side_vert(k, which, z):
                    nrm = corner[k][which]
                    key = (k, round(float(nrm[0]), 6), round(float(nrm[1]), 6), z)
                    if key not in cache:
                        cache[key] = len(verts)
                        col = cl[k]
                        verts.append((float(p[k][0]), float(p[k][1]), z,
                                      float(nrm[0]), float(nrm[1]), 0.0, *col))
                    return cache[key]

                for k in range(n):
                    k2 = (k + 1) % n
                    a_f = side_vert(k, 1, half)
                    a_b = side_vert(k, 1, -half)
                    b_f = side_vert(k2, 0, half)
                    b_b = side_vert(k2, 0, -half)
                    # Outward-facing quad, CCW seen from outside.
                    tris.append((a_b, b_b, b_f))
                    tris.append((a_b, b_f, a_f))

    if len(verts) > 65535:
        sys.exit('too many vertices for 16-bit indices: %d' % len(verts))

    v = np.array(verts)
    ext = np.abs(v[:, :3]).max()
    qpos = np.round(v[:, :3] / ext * 32767).astype(int)
    qn = np.round(v[:, 3:6] * 127).astype(int)
    qc = np.clip(np.round(v[:, 6:9]), 0, 255).astype(int)
    idx = [i for t in tris for i in t]
    size = len(v) * 16 + len(idx) * 2

    with open(args.out, 'w') as fh:
        fh.write('/*\n * vgx splash mesh: the Vita GX logo, extruded.\n')
        fh.write(' * Generated by tools/splash/logo2mesh.py from %s; do not edit.\n' % args.png.split('/')[-1])
        fh.write(' * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.\n')
        fh.write(' * %d vertices, %d triangles, %d bytes. Positions are S16N times\n'
                 ' * VGXI_SPLASH_EXTENT model units (logo 2 units wide).\n */\n' %
                 (len(v), len(tris), size))
        fh.write('#define VGXI_SPLASH_VERTEX_COUNT %d\n' % len(v))
        fh.write('#define VGXI_SPLASH_INDEX_COUNT %d\n' % len(idx))
        fh.write('#define VGXI_SPLASH_EXTENT %.6ff\n' % ext)
        fh.write('#define VGXI_SPLASH_HEIGHT %.6ff /* logo height, model units */\n' % (H * scale))
        fh.write('#define VGXI_SPLASH_DEPTH %.6ff\n\n' % args.depth)
        fh.write('/* x, y, z, 0 (S16N); nx, ny, nz, 0 (S8N); r, g, b, a */\n')
        fh.write('static const struct { int16_t pos[4]; int8_t nrm[4]; uint8_t col[4]; }\n')
        fh.write('vgxi_splash_vertices[VGXI_SPLASH_VERTEX_COUNT] __attribute__((aligned(16))) = {\n')
        for p, nn, c in zip(qpos, qn, qc):
            fh.write('\t{{%d,%d,%d,0},{%d,%d,%d,0},{%d,%d,%d,255}},\n' %
                     (p[0], p[1], p[2], nn[0], nn[1], nn[2], c[0], c[1], c[2]))
        fh.write('};\n\nstatic const uint16_t vgxi_splash_indices[VGXI_SPLASH_INDEX_COUNT] = {\n')
        for k in range(0, len(idx), 12):
            fh.write('\t' + ','.join(str(i) for i in idx[k:k + 12]) + ',\n')
        fh.write('};\n')

    if args.obj:
        with open(args.obj, 'w') as fh:
            for row in v:
                fh.write('v %f %f %f %f %f %f\n' % (row[0], row[1], row[2],
                         row[6] / 255, row[7] / 255, row[8] / 255))
            for row in v:
                fh.write('vn %f %f %f\n' % (row[3], row[4], row[5]))
            for a, b, c in tris:
                fh.write('f %d//%d %d//%d %d//%d\n' % (a + 1, a + 1, b + 1, b + 1, c + 1, c + 1))

    print('%d shapes, %d holes, %d vertices, %d triangles, %d bytes' %
          (stats['loops'], stats['holes'], len(v), len(tris), size))


if __name__ == '__main__':
    main()
