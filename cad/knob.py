"""
Ink Handheld - joystick knob (thumb cap) for the Concept C front frame (build123d).

The module's stick is a flat metal blade. Like the Xbox cap that fits it, the knob grips the
blade in a blind rectangular socket (press fit, corner reliefs, lead-in chamfer). Shape: a
16 mm disc with a shallow dish, raised concentric rings and a fluted edge, on a 48 deg cone
that reaches down into the frame hole. The cone keeps everything inside the swing envelope:
at full tilt + full press the knob stays >= 0.5 mm from the frame and the module plate.

Coordinates (mm): Z = 0 is the frame's top surface, the stick axis is X = Y = 0 and
concentric with the frame hole (as concept_c.py places it). +Z is up, out of the case.
The knob prints in the same orientation it is used: dish up, socket opening on the bed.

Run:  python knob.py   -> cad/out/knob*.step|stl (already in print orientation), renders, clearance table
      (needs build123d, trimesh, shapely, matplotlib; run from cad/ so concept_c imports)
Every value marked MEASURE was estimated from photos; check it with calipers before printing.
"""
from pathlib import Path
import math

import numpy as np
from build123d import *

# --------------------------------------------------- frame (from concept_c.py)
JOY_HOLE_D = 18.0               # frame opening
CHAMFER = 1.0                   # 45 deg chamfer at the top of the opening (18 -> 20 mm)
PLATE_T = 1.5                   # front plate thickness
MODULE_TOP = -2.0               # module metal plate: 0.5 below the plate's inner face
MODULE_HOLE_D = 6.8             # MEASURE round hole in the module plate around the stem

# --------------------------------------------------------------- stick (MEASURE)
BLADE_W, BLADE_T = 1.25, 0.95   # MEASURE blade cross-section (photo: ~1.2 x ~1.0)
TIP_Z = 6.7                     # MEASURE blade tip above the frame top (photo: ~6.7)
PIVOT_Z = -5.0                  # MEASURE gimbal centre, ~3 mm under the module plate
TILT = 25.0                     # MEASURE max stick deflection, deg
PRESS = 0.6                     # MEASURE push-switch travel (typ. 0.3-0.5) + margin
MIN_CLEAR = 0.5                 # required clearance at full tilt + full press

# ------------------------------------------------------------------------ knob
SOCKET_CLR = 0.15               # socket = blade + this (each dimension, total)
VARIANTS = {"tight": 0.05, "std": 0.15, "loose": 0.25}
CORNER_RELIEF_D = 0.5           # round reliefs in the socket corners (sharp blade corners)
MOUTH_CHAMFER = 0.4
FLOOR = 1.0                     # solid above the blade tip at the dish centre
R_TOP = 8.0                     # 16 mm thumb disc
DISH_R = 6.4                    # dish radius at the rim
DISH_DEPTH = 0.7
EDGE_H = 1.3                    # vertical edge band of the disc
CONE_ANGLE = 48.0               # underside cone from horizontal (>= 45: prints unsupported)
BOSS_R = 2.8                    # bottom of the cone around the socket (flat on the bed)
BOSS_CHAMFER = 0.3
RIDGE_R = (2.2, 4.2)            # raised rings in the dish
RIDGE_W, RIDGE_H = 0.7, 0.3
FLUTES, FLUTE_D, FLUTE_DEPTH = 24, 1.2, 0.35
TOP_FILLET = 0.9

# derived heights (installed, stick centred and at rest)
DISH_Z = TIP_Z + FLOOR                                 # dish centre
TOP_Z = DISH_Z + DISH_DEPTH                            # rim
EDGE_Z = TOP_Z - EDGE_H                                # disc underside edge
BOSS_Z = EDGE_Z - (R_TOP - BOSS_R) * math.tan(math.radians(CONE_ANGLE))
DISH_SPHERE = (DISH_R ** 2 + DISH_DEPTH ** 2) / (2 * DISH_DEPTH)


def profile():
    """Outer half-profile (r, z) of the knob body, before the dish."""
    c = BOSS_CHAMFER
    return [(0, BOSS_Z), (BOSS_R - c, BOSS_Z), (BOSS_R, BOSS_Z + c), (R_TOP, EDGE_Z),
            (R_TOP, TOP_Z), (0, TOP_Z)]


def dish_z(r):
    return TOP_Z - DISH_DEPTH + DISH_SPHERE - math.sqrt(DISH_SPHERE ** 2 - r ** 2)


def make_knob(clr=SOCKET_CLR, marks=0):
    with BuildSketch(Plane.XZ) as sk:
        Polygon(*profile(), align=None)
    body = revolve(sk.sketch, Axis.Z)
    body = fillet(body.edges().filter_by(GeomType.CIRCLE).group_by(Axis.Z)[-1], TOP_FILLET)

    # dish, then raised rings that follow it
    body -= Pos(0, 0, DISH_Z + DISH_SPHERE) * Sphere(DISH_SPHERE)
    for r in RIDGE_R:
        z = dish_z(r) - RIDGE_W / 2 + RIDGE_H
        with BuildSketch(Plane.XZ) as rs:
            with Locations((r, z)):
                Circle(RIDGE_W / 2)
        ring = revolve(rs.sketch, Axis.Z)
        body += ring

    # fluted edge
    for i in range(FLUTES):
        a = 2 * math.pi * i / FLUTES
        rr = R_TOP + FLUTE_D / 2 - FLUTE_DEPTH
        body -= Pos(rr * math.cos(a), rr * math.sin(a), (EDGE_Z + TOP_Z) / 2 + 0.5) * Cylinder(
            FLUTE_D / 2, TOP_Z - EDGE_Z + 1.0)

    # socket: blind, bottom = blade tip, corner reliefs, lead-in chamfer
    w, t = BLADE_W + clr, BLADE_T + clr
    depth = TIP_Z - BOSS_Z
    zc = BOSS_Z + depth / 2 - 0.5
    body -= Pos(0, 0, zc) * Box(w, t, depth + 1)
    for sx in (-1, 1):
        for sy in (-1, 1):
            body -= Pos(sx * (w / 2 - 0.1), sy * (t / 2 - 0.1), zc) * Cylinder(CORNER_RELIEF_D / 2, depth + 1)
    m = MOUTH_CHAMFER
    body -= Pos(0, 0, BOSS_Z - 0.01) * Cone(math.hypot(w, t) / 2 + m, math.hypot(w, t) / 2 * 0.6, m + 0.01,
                                           align=(Align.CENTER, Align.CENTER, Align.MIN))

    # variant marks: 1-3 dimples on the underside cone
    rm = 5.6
    zm = BOSS_Z + (rm - BOSS_R) * math.tan(math.radians(CONE_ANGLE))
    for i in range(marks):
        a = math.radians(90 + (i - (marks - 1) / 2) * 14)
        body -= Pos(rm * math.cos(a), rm * math.sin(a), zm) * Sphere(0.45)
    return body


def make_gauge():
    """Socket gauge: one bar, six sockets from -0.05 to +0.60 over the nominal blade."""
    clrs = [-0.05, 0.05, 0.15, 0.25, 0.40, 0.60]
    pitch, h = 5.0, 6.0
    bar = Pos(0, 0, h / 2) * Box(pitch * len(clrs) + 2, 6.0, h)
    bar = fillet(bar.edges().filter_by(Axis.Z), 1.0)
    for i, c in enumerate(clrs):
        x = (i - (len(clrs) - 1) / 2) * pitch
        w, t = BLADE_W + c, BLADE_T + c
        bar -= Pos(x, 0, h / 2 + 1.0) * Box(w, t, h)            # 5 mm deep, open at the top
        for sx in (-1, 1):
            for sy in (-1, 1):
                bar -= Pos(x + sx * (w / 2 - 0.1), sy * (t / 2 - 0.1), h / 2 + 1.0) * Cylinder(
                    CORNER_RELIEF_D / 2, h)
        for k in range(i + 1):                                   # i+1 notches on the front face
            bar -= Pos(x + (k - i / 2) * 0.7, -3.0, h - 0.6) * Box(0.35, 0.8, 1.4)
    return bar, clrs


# ------------------------------------------------------------- clearance check
def frame_sdf(rho, z):
    """Signed distance (+ outside) to the frame plate cross-section around the hole axis."""
    r0 = JOY_HOLE_D / 2
    poly = np.array([(r0, -PLATE_T), (r0, -CHAMFER), (r0 + CHAMFER, 0.0), (60, 0.0), (60, -PLATE_T)])
    p = np.stack([rho, z], axis=1)
    d = np.full(len(p), np.inf)
    inside = np.zeros(len(p), bool)
    for i in range(len(poly)):
        a, b = poly[i], poly[(i + 1) % len(poly)]
        ab = b - a
        t = np.clip(((p - a) @ ab) / (ab @ ab), 0, 1)
        d = np.minimum(d, np.linalg.norm(p - (a + t[:, None] * ab), axis=1))
        cond = (a[1] > p[:, 1]) != (b[1] > p[:, 1])
        xi = a[0] + (p[:, 1] - a[1]) * ab[0] / np.where(ab[1] == 0, 1, ab[1])
        inside ^= cond & (p[:, 0] < xi)
    return np.where(inside, -d, d)


def pose(pts, tilt, azim, press):
    a, f = math.radians(tilt), math.radians(azim)
    k = np.array([-math.sin(f), math.cos(f), 0.0])               # tilt toward azimuth f
    K = np.array([[0, -k[2], k[1]], [k[2], 0, -k[0]], [-k[1], k[0], 0]])
    R = np.eye(3) + math.sin(a) * K + (1 - math.cos(a)) * K @ K
    piv = np.array([0, 0, PIVOT_Z])
    return (pts - piv) @ R.T + piv - np.array([0, 0, press])


def clearance(pts, tilt, press, offset=0.0, azims=range(0, 360, 10)):
    """Min distance of knob points to frame and module plate over tilt directions.
    offset: stick axis vs frame hole axis (mm, along +X)."""
    best = np.inf
    for f in azims:
        q = pose(pts, tilt, f, press)
        rho = np.hypot(q[:, 0] - offset, q[:, 1])
        df = frame_sdf(rho, q[:, 2])
        rs = np.hypot(q[:, 0], q[:, 1])
        dm = np.where(rs >= MODULE_HOLE_D / 2, q[:, 2] - MODULE_TOP, np.inf)
        best = min(best, df.min(), dm.min())
    return best


def check(knob_stl):
    import trimesh
    m = trimesh.load(knob_stl)
    m.apply_translation([0, 0, BOSS_Z])                          # back to installed height
    pts = np.vstack([m.vertices, trimesh.sample.sample_surface_even(m, 60000, seed=1)[0]])
    rows = []
    for tilt in (0, 10, 20, TILT):
        for press in (0, PRESS):
            rows.append((tilt, press, clearance(pts, tilt, press)))
    print("clearance (stick centred):  tilt  press  min clearance")
    for t, p, c in rows:
        print(f"                            {t:4.0f}  {p:4.1f}   {c:5.2f} mm")
    # limits
    tmax = next(t for t in np.arange(TILT, 45, 0.5) if clearance(pts, t, PRESS) < MIN_CLEAR)
    emax = next(e for e in np.arange(0, 6, 0.1) if clearance(pts, TILT, PRESS, e) < MIN_CLEAR)
    print(f"max tilt with full press and >= {MIN_CLEAR} mm: {tmax - 0.5:.1f} deg")
    print(f"max stick offset from the hole centre at {TILT:.0f} deg + press: {emax - 0.1:.1f} mm")
    # lowest blade tip that still clears (knob sits lower when the tip is lower)
    for dz in np.arange(0, 3.01, 0.1):
        if clearance(pts - [0, 0, dz], TILT, PRESS) < MIN_CLEAR:
            break
    print(f"blade tip may be up to {dz - 0.1:.1f} mm lower than TIP_Z={TIP_Z} before it fails")
    return rows, pts, tmax - 0.5, emax - 0.1


# --------------------------------------------------------------------- renders
def section_outline():
    """Closed 2D outline (x, z) of the knob in a plane through its axis."""
    half = [(r, z) for r, z in profile()[1:-1]]
    dish = [(r, dish_z(r)) for r in np.linspace(DISH_R, 0, 25)]
    right = half + [(DISH_R, TOP_Z)] + dish
    left = [(-x, z) for x, z in reversed(right)]
    return np.array([(0, BOSS_Z)] + right + left[1:])


def render_clearance(path, rows, tmax):
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    from matplotlib.patches import Polygon as MPoly

    fig, axs = plt.subplots(1, 3, figsize=(16, 5.6))
    r0 = JOY_HOLE_D / 2
    states = [(0, 0, "at rest"), (0, PRESS, f"pressed {PRESS} mm"), (TILT, PRESS, f"{TILT:.0f} deg tilt + pressed")]
    outline = section_outline()
    for ax, (tilt, press, title) in zip(axs, states):
        for s in (-1, 1):
            fr = [(s * r0, -PLATE_T), (s * r0, -CHAMFER), (s * (r0 + CHAMFER), 0), (s * 16, 0), (s * 16, -PLATE_T)]
            ax.add_patch(MPoly(fr, closed=True, fc="#555", ec="k"))
            ax.add_patch(MPoly([(s * MODULE_HOLE_D / 2, MODULE_TOP), (s * 8, MODULE_TOP), (s * 8, MODULE_TOP - 0.5),
                                (s * MODULE_HOLE_D / 2, MODULE_TOP - 0.5)], closed=True, fc="#bbb", ec="k"))
        a = math.radians(tilt)
        R = np.array([[math.cos(a), math.sin(a)], [-math.sin(a), math.cos(a)]])
        piv = np.array([0, PIVOT_Z])
        if tilt or press:
            ax.add_patch(MPoly(outline, closed=True, fc="none", ec="#e08", ls="--", lw=0.8))
        o = (outline - piv) @ R.T + piv - [0, press]
        ax.add_patch(MPoly(o, closed=True, fc="#2a6fdb", ec="k", alpha=0.85))
        blade = np.array([(-BLADE_W / 2, PIVOT_Z), (BLADE_W / 2, PIVOT_Z), (BLADE_W / 2, TIP_Z), (-BLADE_W / 2, TIP_Z)])
        ax.add_patch(MPoly((blade - piv) @ R.T + piv - [0, press], closed=True, fc="#ccc", ec="k"))
        ax.plot(*piv, "k+", ms=10)
        c = next(cc for t, p, cc in rows if t == tilt and p == press)
        ax.set_title(f"{title}\nmin clearance {c:.2f} mm")
        ax.set_xlim(-14, 14)
        ax.set_ylim(-6, 11)
        ax.set_aspect("equal")
        ax.axhline(0, color="#999", lw=0.5)
        ax.grid(alpha=0.2)
    fig.suptitle(f"Knob in the frame hole (section through the stick, mm; Z=0 frame top). "
                 f"Clears >= {MIN_CLEAR} mm up to {tmax:.1f} deg + {PRESS} mm press", fontsize=11)
    fig.tight_layout()
    fig.savefig(path, dpi=130)


def render_views(path, knob_stl, frame_stl=None, frame_top=None, joy_x=None):
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    from mpl_toolkits.mplot3d.art3d import Poly3DCollection
    import trimesh

    def draw(ax, parts):
        """One collection for all parts so matplotlib depth-sorts their faces together."""
        light = np.array([0.3, -0.5, 0.8])
        light /= np.linalg.norm(light)
        tris, cols = [], []
        for mesh, color in parts:
            shade = 0.3 + 0.7 * np.clip(mesh.face_normals @ light, 0, 1)
            tris.append(mesh.vertices[mesh.faces])
            cols.append(np.array(matplotlib.colors.to_rgb(color))[None, :] * shade[:, None])
        ax.add_collection3d(Poly3DCollection(np.vstack(tris), facecolors=np.clip(np.vstack(cols), 0, 1),
                                             edgecolors="none"))

    knob = trimesh.load(knob_stl)
    knob.apply_translation([0, 0, BOSS_Z])                       # back to installed height
    panels = [("knob", 35, -60), ("underside", -35, -60)]
    if frame_stl:
        panels += [("on the frame, at rest", 28, -65), (f"on the frame, {TILT:.0f} deg tilt + {PRESS} mm press", 28, -65)]
    rows = 2 if frame_stl else 1
    cols = len(panels) // rows
    fig = plt.figure(figsize=(6.5 * cols, 5.5 * rows))
    frame = None
    if frame_stl:
        frame = trimesh.load(frame_stl)
        frame.apply_translation([-joy_x, 0, -frame_top])
        for n, o in (((1, 0, 0), (-15, 0, 0)), ((-1, 0, 0), (15, 0, 0)), ((0, 1, 0), (0, -15, 0)),
                     ((0, -1, 0), (0, 15, 0)), ((0, 0, 1), (0, 0, -PLATE_T - 0.01))):
            frame = frame.slice_plane(o, n)
        plate = trimesh.creation.cylinder(radius=8.0, height=0.5)
        plate.apply_translation([0, 0, MODULE_TOP - 0.25])
        blade = trimesh.creation.box([BLADE_W, BLADE_T, TIP_Z - MODULE_TOP])
        blade.apply_translation([0, 0, (TIP_Z + MODULE_TOP) / 2])
    for i, (title, elev, azim) in enumerate(panels):
        ax = fig.add_subplot(rows, cols, i + 1, projection="3d")
        if frame is None or i < 2:
            draw(ax, [(knob, "#2a6fdb")])
            lim = 9
            ax.set_zlim(BOSS_Z - 1, BOSS_Z + 2 * lim - 1)
        else:
            k, b = knob.copy(), blade.copy()
            if "tilt" in title:
                k.vertices = pose(k.vertices, TILT, 0, PRESS)
                b.vertices = pose(b.vertices, TILT, 0, PRESS)
            draw(ax, [(frame, "#3a3a3a"), (plate, "#b8b8b0"), (b, "#999"), (k, "#2a6fdb")])
            lim = 14
            ax.set_zlim(-lim + 4, lim + 4)
        ax.set_xlim(-lim, lim)
        ax.set_ylim(-lim, lim)
        ax.set_box_aspect((1, 1, 1))
        ax.view_init(elev, azim)
        ax.set_axis_off()
        ax.set_title(title)
    fig.tight_layout()
    fig.savefig(path, dpi=130)


def report():
    print(f"knob: D {2 * R_TOP:.1f} mm, rim {TOP_Z:.2f} / dish centre {DISH_Z:.2f} above the frame top, "
          f"bottom of cone {BOSS_Z:.2f}, overall height {TOP_Z - BOSS_Z:.2f}")
    print(f"socket {BLADE_W}+c x {BLADE_T}+c, depth {TIP_Z - BOSS_Z:.2f}; variants {VARIANTS}")


if __name__ == "__main__":
    here = Path(__file__).parent
    out, prn = here / "out", here / "print"
    out.mkdir(exist_ok=True)
    report()
    for i, (name, c) in enumerate(VARIANTS.items()):
        k = Pos(0, 0, -BOSS_Z) * make_knob(c, marks=i + 1)       # print orientation: socket on the bed
        print(f"knob_{name}: clr {c:.2f}", "valid" if k.is_valid else "INVALID", f"vol={k.volume:.0f} mm3")
        stem = "knob" if name == "std" else f"knob_{name}"
        export_step(k, str(out / f"{stem}.step"))
        export_stl(k, str(out / f"{stem}.stl"), tolerance=0.01, angular_tolerance=0.1)
    gauge, clrs = make_gauge()
    print("socket gauge clearances (notches 1..6):", clrs, "valid" if gauge.is_valid else "INVALID")
    export_step(gauge, str(out / "knob_socket_gauge.step"))
    export_stl(gauge, str(out / "knob_socket_gauge.stl"), tolerance=0.01, angular_tolerance=0.1)

    rows, pts, tmax, emax = check(str(out / "knob.stl"))
    render_clearance(out / "knob_clearance.png", rows, tmax)
    render_views(out / "knob_preview.png", str(out / "knob.stl"))
    import concept_c as cc
    render_views(out / "knob_on_frame.png", str(out / "knob.stl"), str(out / "concept_c_frame.stl"), cc.H, cc.JOY_X)
