# -*- coding: utf-8 -*-
"""
Desert Eagle mesh generator for hwrx-overlay (menu gun overlay).

Builds a low-poly Desert Eagle in *hand space* (OpenXR grip frame:
+X right, +Y up, -Z forward) and emits:
  - ov_eagle_mesh.h : vertex arrays for the static part and the sliding part
  - preview PNGs    : quick software-rasterised checks

All modelling is done in "gun coords" (f forward, y up, x right) and mapped
to hand space as (x, y, z=-f).  The grip centre ends up at the hand origin.
"""
import math
import struct
import zlib
import os

# Attach shift: moves the grip centre onto the hand pose origin.
AT_F = 0.030
AT_Y = 0.020

# Colours: (r, g, b, spec)
C_SLIDE = (0.40, 0.41, 0.45, 0.95)
C_FRAME = (0.30, 0.31, 0.34, 0.75)
C_BARREL = (0.36, 0.37, 0.41, 0.90)
C_GRIP = (0.11, 0.11, 0.12, 0.25)
C_SMALL = (0.20, 0.20, 0.23, 0.55)
C_SIGHT = (0.15, 0.15, 0.17, 0.35)
C_BORE = (0.015, 0.015, 0.015, 0.0)

STATIC = []  # list of (p(3), n(3), c(4))
SLIDE = []


def add(tri_list, p, n, c):
    tri_list.append((p, n, (c[0], c[1], c[2], c[3])))


def hand(f, y, x):
    return (x, y, -(f + AT_F) + AT_F - AT_F) if False else (x, y + AT_Y, -(f + AT_F))


def n_hand(nf, ny, nx):
    return (nx, ny, -nf)


def area2(poly):
    s = 0.0
    n = len(poly)
    for i in range(n):
        x0, y0 = poly[i]
        x1, y1 = poly[(i + 1) % n]
        s += x0 * y1 - x1 * y0
    return s


def earclip(poly):
    """Triangulate a simple 2D polygon (returns list of index triples)."""
    n = len(poly)
    idx = list(range(n))
    if area2(poly) < 0:
        idx.reverse()
    tris = []

    def cross(o, a, b):
        return (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0])

    def inside(p, a, b, c):
        d1 = cross(a, b, p)
        d2 = cross(b, c, p)
        d3 = cross(c, a, p)
        neg = (d1 < 0) or (d2 < 0) or (d3 < 0)
        pos = (d1 > 0) or (d2 > 0) or (d3 > 0)
        return not (neg and pos)

    guard = 0
    while len(idx) > 3 and guard < 2000:
        guard += 1
        m = len(idx)
        done = False
        for i in range(m):
            i0, i1, i2 = idx[(i - 1) % m], idx[i], idx[(i + 1) % m]
            a, b, c = poly[i0], poly[i1], poly[i2]
            if cross(a, b, c) <= 1e-12:
                continue
            ok = True
            for j in idx:
                if j in (i0, i1, i2):
                    continue
                p = poly[j]
                if abs(cross(a, b, p)) < 1e-12 or abs(cross(b, c, p)) < 1e-12 or abs(cross(c, a, p)) < 1e-12:
                    # on the boundary: treat as inside only if strictly inside bbox
                    pass
                if inside(p, a, b, c) and p != a and p != b and p != c:
                    ok = False
                    break
            if ok:
                tris.append((i0, i1, i2))
                del idx[i]
                done = True
                break
        if not done:
            break
    if len(idx) == 3:
        tris.append((idx[0], idx[1], idx[2]))
    return tris


def extrude_x(out, poly_fy, x0, x1, c):
    """Profile in (f, y), extruded along x from x0 to x1."""
    poly = list(poly_fy)
    if area2(poly) < 0:
        poly.reverse()
    tris = earclip(poly)
    for t in tris:
        for xi, nx in ((x0, -1.0), (x1, 1.0)):
            for k in t:
                f, y = poly[k]
                add(out, hand(f, y, xi), n_hand(0.0, 0.0, nx), c)
    n = len(poly)
    for i in range(n):
        f0, y0 = poly[i]
        f1, y1 = poly[(i + 1) % n]
        df, dy = f1 - f0, y1 - y0
        L = math.hypot(df, dy)
        if L < 1e-9:
            continue
        # outward normal for CCW polygon in (f,y)
        nf, ny = dy / L, -df / L
        nh = n_hand(nf, ny, 0.0)
        a = hand(f0, y0, x0)
        b = hand(f0, y0, x1)
        cc = hand(f1, y1, x1)
        d = hand(f1, y1, x0)
        for tri in ((a, b, cc), (a, cc, d)):
            for p in tri:
                add(out, p, nh, c)


def extrude_f(out, poly_xy, f0, f1, c):
    """Profile in (x, y), extruded along f from f0 to f1."""
    poly = list(poly_xy)
    if area2(poly) < 0:
        poly.reverse()
    tris = earclip(poly)
    for t in tris:
        for f, nf in ((f0, -1.0), (f1, 1.0)):
            for k in t:
                x, y = poly[k]
                add(out, hand(f, y, x), n_hand(nf, 0.0, 0.0), c)
    n = len(poly)
    for i in range(n):
        x0, y0 = poly[i]
        x1, y1 = poly[(i + 1) % n]
        dx, dy = x1 - x0, y1 - y0
        L = math.hypot(dx, dy)
        if L < 1e-9:
            continue
        nx, ny = dy / L, -dx / L
        nh = n_hand(0.0, ny, nx)
        a = hand(f0, y0, x0)
        b = hand(f0, y1, x1) if False else hand(f0, y1, x1)
        a = hand(f0, y0, x0)
        b = hand(f0, y0, x1)
        cc = hand(f1, y1, x1)
        d = hand(f1, y1, x0)
        for tri in ((a, b, cc), (a, cc, d)):
            for p in tri:
                add(out, p, nh, c)


def box(out, f0, f1, y0, y1, x0, x1, c):
    extrude_f(out, [(x0, y0), (x1, y0), (x1, y1), (x0, y1)], f0, f1, c)


def build():
    # ---------------- slide (moving part) ----------------
    slide_xs = [(-0.016, 0.050), (-0.016, 0.071), (-0.011, 0.079), (0.011, 0.079), (0.016, 0.071), (0.016, 0.050)]
    extrude_f(SLIDE, slide_xs, -0.050, 0.172, C_SLIDE)
    # a shallow longitudinal groove on both sides to break the slab look
    for sx in (-0.0161, 0.0161):
        extrude_x(SLIDE, [(-0.040, 0.057), (0.160, 0.057), (0.160, 0.0595), (-0.040, 0.0595)], sx,
                  sx + (0.0002 if sx > 0 else -0.0002), (0.12, 0.12, 0.14, 0.3))
    # rear sight (two blocks with a notch in the middle)
    box(SLIDE, -0.048, -0.034, 0.079, 0.090, 0.0036, 0.0115, C_SIGHT)
    box(SLIDE, -0.048, -0.034, 0.079, 0.090, -0.0115, -0.0036, C_SIGHT)

    # ---------------- barrel + frame + rest (static) ----------------
    barrel_xs = [(-0.0125, 0.052), (-0.0125, 0.065), (-0.007, 0.076), (0.007, 0.076), (0.0125, 0.065), (0.0125, 0.052)]
    extrude_f(STATIC, barrel_xs, 0.172, 0.220, C_BARREL)
    # front sight
    box(STATIC, 0.196, 0.208, 0.076, 0.090, -0.0016, 0.0016, C_SIGHT)
    # muzzle bore (dark disc just in front of the muzzle face)
    bore = [(math.cos(a) * 0.007, 0.064 + math.sin(a) * 0.007) for a in [i * math.pi / 4 for i in range(8)]]
    tris = earclip(bore)
    for t in tris:
        for k in t:
            x, y = bore[k]
            add(STATIC, hand(0.2205, y, x), n_hand(1.0, 0.0, 0.0), C_BORE)

    # frame
    extrude_x(STATIC,
              [(-0.060, 0.030), (0.088, 0.030), (0.088, 0.040), (0.172, 0.040), (0.172, 0.050), (-0.060, 0.050),
               (-0.070, 0.040)],
              -0.0145, 0.0145, C_FRAME)

    # trigger guard ring
    outer = [(0.090, 0.032), (0.090, -0.006), (0.080, -0.021), (0.056, -0.026), (0.030, -0.026), (0.020, -0.014),
             (0.018, 0.004), (0.018, 0.032)]
    inner = [(0.083, 0.032), (0.083, -0.004), (0.075, -0.015), (0.054, -0.019), (0.032, -0.019), (0.026, -0.010),
             (0.025, 0.004), (0.025, 0.032)]
    gw = 0.010
    m = len(outer)
    for i in range(m):
        o0, o1 = outer[i], outer[(i + 1) % m]
        i0, i1 = inner[i], inner[(i + 1) % m]
        # front/back faces (two sides of the band) as quads, flat normals
        for (p0, p1, sgn) in ((o0, o1, -1.0), (i1, i0, 1.0)):
            a = hand(p0[0], p0[1], sgn * gw)
            b = hand(p1[0], p1[1], sgn * gw)
            da = (p1[0] - p0[0], p1[1] - p0[1])
            L = math.hypot(*da) or 1.0
            # normal roughly perpendicular to the path; direction is only cosmetic here
            nh = n_hand(da[1] / L * sgn, -da[0] / L * sgn, 0.0)
            for tri in ((a, b, hand(p1[0], p1[1], -sgn * gw)),):
                add(STATIC, a, nh, C_FRAME)
                add(STATIC, b, nh, C_FRAME)
                add(STATIC, hand(p1[0], p1[1], -sgn * gw), nh, C_FRAME)
                add(STATIC, a, nh, C_FRAME)
                add(STATIC, hand(p1[0], p1[1], -sgn * gw), nh, C_FRAME)
                add(STATIC, hand(p0[0], p0[1], -sgn * gw), nh, C_FRAME)
        # rim faces (x = +-gw)
        a = hand(o0[0], o0[1], gw)
        b = hand(o1[0], o1[1], gw)
        cc = hand(i1[0], i1[1], gw)
        d = hand(i0[0], i0[1], gw)
        for tri in ((a, b, cc), (a, cc, d)):
            for p in tri:
                add(STATIC, p, n_hand(0, 0, 1.0), C_FRAME)
        a = hand(o0[0], o0[1], -gw)
        b = hand(o1[0], o1[1], -gw)
        cc = hand(i1[0], i1[1], -gw)
        d = hand(i0[0], i0[1], -gw)
        for tri in ((a, b, cc), (a, cc, d)):
            for p in tri:
                add(STATIC, p, n_hand(0, 0, -1.0), C_FRAME)

    # grip
    extrude_x(STATIC,
              [(-0.050, 0.032), (0.018, 0.032), (-0.010, -0.072), (-0.078, -0.072)],
              -0.0155, 0.0155, C_GRIP)
    # grip side panels (slightly proud, lighter texture band)
    extrude_x(STATIC,
              [(-0.046, 0.018), (0.004, 0.018), (-0.018, -0.060), (-0.068, -0.060)],
              -0.0162, 0.0162, (0.16, 0.16, 0.17, 0.2))

    # trigger
    extrude_x(STATIC, [(0.043, 0.032), (0.037, 0.032), (0.033, 0.020), (0.036, 0.010), (0.041, 0.014), (0.046, 0.026)],
              -0.0035, 0.0035, C_SMALL)
    # hammer
    extrude_x(STATIC, [(-0.050, 0.048), (-0.062, 0.054), (-0.070, 0.044), (-0.058, 0.038)], -0.004, 0.004, C_SMALL)


# ---------------------------------------------------------------- preview
def render_png(path, verts, size, eye, target, fov_deg, light):
    W, H = size
    ex, ey, ez = eye
    tx, ty, tz = target
    f = (tx - ex, ty - ey, tz - ez)
    fl = math.sqrt(sum(v * v for v in f))
    f = tuple(v / fl for v in f)
    up = (0.0, 1.0, 0.0)
    r = (f[1] * up[2] - f[2] * up[1], f[2] * up[0] - f[0] * up[2], f[0] * up[1] - f[1] * up[0])
    rl = math.sqrt(sum(v * v for v in r))
    r = tuple(v / rl for v in r)
    u = (r[1] * f[2] - r[2] * f[1], r[2] * f[0] - r[0] * f[2], r[0] * f[1] - r[1] * f[0])
    t = math.tan(math.radians(fov_deg) * 0.5)
    asp = W / H
    img = bytearray([16, 18, 22] * W * H)
    zb = [1e9] * (W * H)
    L = light
    Ll = math.sqrt(sum(v * v for v in L))
    L = tuple(v / Ll for v in L)
    HH = (L[0] + -f[0], L[1] + -f[1], L[2] + -f[2])

    def proj(p):
        dx, dy, dz = p[0] - ex, p[1] - ey, p[2] - ez
        xc = dx * r[0] + dy * r[1] + dz * r[2]
        yc = dx * u[0] + dy * u[1] + dz * u[2]
        zc = dx * f[0] + dy * f[1] + dz * f[2]
        if zc < 0.01:
            return None
        return (W * 0.5 + xc / zc / (t * asp) * W * 0.5, H * 0.5 - yc / zc / t * H * 0.5, zc)

    nv = len(verts)
    for i in range(0, nv, 3):
        tri = [verts[i], verts[i + 1], verts[i + 2]]
        ps = [proj(p[0]) for p in tri]
        if any(p is None for p in ps):
            continue
        n = tri[0][1]
        # face normal from vertex normals average
        nn = (tri[0][1][0] + tri[1][1][0] + tri[2][1][0], tri[0][1][1] + tri[1][1][1] + tri[2][1][1],
              tri[0][1][2] + tri[1][1][2] + tri[2][1][2])
        nl = math.sqrt(sum(v * v for v in nn)) or 1.0
        nn = tuple(v / nl for v in nn)
        ndl = max(0.0, nn[0] * L[0] + nn[1] * L[1] + nn[2] * L[2])
        hh_l = math.sqrt(sum(v * v for v in HH)) or 1.0
        ndh = max(0.0, (nn[0] * HH[0] + nn[1] * HH[1] + nn[2] * HH[2]) / hh_l)
        spec = (ndh ** 40) * tri[0][2][3]
        amb = 0.30
        col = [min(1.0, tri[0][2][k] * (amb + ndl) + spec) for k in range(3)]
        rgb = bytes(int(255 * min(1.0, c)) for c in col)
        x0, y0, z0 = ps[0]
        x1, y1, z1 = ps[1]
        x2, y2, z2 = ps[2]
        minx = max(0, int(min(x0, x1, x2)))
        maxx = min(W - 1, int(max(x0, x1, x2)) + 1)
        miny = max(0, int(min(y0, y1, y2)))
        maxy = min(H - 1, int(max(y0, y1, y2)) + 1)
        den = (y1 - y2) * (x0 - x2) + (x2 - x1) * (y0 - y2)
        if abs(den) < 1e-9:
            continue
        for py in range(miny, maxy + 1):
            for px in range(minx, maxx + 1):
                w0 = ((y1 - y2) * (px - x2) + (x2 - x1) * (py - y2)) / den
                w1 = ((y2 - y0) * (px - x2) + (x0 - x2) * (py - y2)) / den
                w2 = 1 - w0 - w1
                if w0 < 0 or w1 < 0 or w2 < 0:
                    continue
                z = w0 * z0 + w1 * z1 + w2 * z2
                idx = py * W + px
                if z < zb[idx]:
                    zb[idx] = z
                    o = idx * 3
                    img[o:o + 3] = rgb
    raw = bytearray()
    for y in range(H):
        raw.append(0)
        raw += img[y * W * 3:(y + 1) * W * 3]

    def chunk(tag, data):
        c = struct.pack(">I", len(data)) + tag + data
        return c + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 2, 0, 0, 0)) + chunk(
        b"IDAT", zlib.compress(bytes(raw), 6)) + chunk(b"IEND", b"")
    with open(path, "wb") as fp:
        fp.write(png)


def to_tris(lst):
    return lst


if __name__ == "__main__":
    build()
    here = os.path.dirname(os.path.abspath(__file__))
    allv = STATIC + SLIDE
    print("static verts", len(STATIC), "slide verts", len(SLIDE))
    render_png(os.path.join(here, "eagle_preview_side.png"), allv, (720, 420), (0.65, 0.10, -0.12),
               (0.0, 0.05, -0.12), 40, (0.5, 0.8, 0.4))
    render_png(os.path.join(here, "eagle_preview_pov.png"), allv, (560, 560), (0.0, 0.165, 0.30),
               (0.0, 0.088, -0.25), 50, (0.3, 0.9, 0.3))
    render_png(os.path.join(here, "eagle_preview_front.png"), allv, (720, 420), (0.26, 0.20, -0.50),
               (0.0, 0.06, -0.12), 40, (0.5, 0.8, 0.4))

    if "--header" in os.sys.argv:
        lines = []
        lines.append("// Generated by gen_eagle.py - Desert Eagle low-poly mesh in hand space (x right, y up, -z forward).")
        lines.append("// Do not edit by hand; tweak gen_eagle.py and re-run with --header.")
        lines.append("#pragma once")
        lines.append("struct ov_eagle_vert { float p[3]; float n[3]; float c[4]; };")
        for name, lst in (("OV_EAGLE_STATIC", STATIC), ("OV_EAGLE_SLIDE", SLIDE)):
            lines.append("static const struct ov_eagle_vert %s[] = {" % name)
            for p, n, c in lst:
                lines.append("    {{%.5ff,%.5ff,%.5ff},{%.4ff,%.4ff,%.4ff},{%.3ff,%.3ff,%.3ff,%.2ff}}," % (
                    p[0], p[1], p[2], n[0], n[1], n[2], c[0], c[1], c[2], c[3]))
            lines.append("};")
            lines.append("#define %s_N ((int)(sizeof(%s) / sizeof(%s[0])))" % (name, name, name))
        lines.append("// Muzzle centre (bore axis) and sight-line height in hand space.")
        lines.append("#define OV_EAGLE_MUZZLE_X %.4ff" % 0.0)
        lines.append("#define OV_EAGLE_MUZZLE_Y %.4ff" % (0.064 + AT_Y))
        lines.append("#define OV_EAGLE_MUZZLE_Z %.4ff" % (-(0.220 + AT_F)))
        lines.append("#define OV_EAGLE_SIGHT_Y %.4ff" % (0.090 + AT_Y))
        with open(os.path.join(here, "ov_eagle_mesh.h"), "w", encoding="utf-8", newline="\n") as fp:
            fp.write("\n".join(lines) + "\n")
        print("wrote ov_eagle_mesh.h")