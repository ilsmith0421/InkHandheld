"""
Ink Handheld - joystick knob (thumb cap) for the Concept C front frame (build123d).

The module's stick is a flat metal blade. Like the Xbox cap that fits it, the knob grips the
blade in a blind rectangular socket (press fit, corner reliefs, lead-in chamfer). Shape: a
dished disc with raised concentric rings and a fluted edge, on a cone that reaches down into the
frame hole. The cone keeps everything inside the swing envelope: at full tilt + full press the
knob stays >= 0.5 mm from the frame and the module plate. Two sizes:
  TALL (knob*)     16 mm disc on the untrimmed blade, rim 8.4 mm above the frame.
  LOW  (knob_low*) 11.2 mm disc on a blade trimmed to TIP_Z_LOW, rim 4.5 mm above the frame;
                   V notch across the rim so it can't be mixed up with the tall one.

Coordinates (mm): Z = 0 is the frame's top surface, the stick axis is X = Y = 0 and
concentric with the frame hole (as concept_c.py places it). +Z is up, out of the case.
The knob prints in the same orientation it is used: dish up, socket opening on the bed.

Run:  python knob.py [knob|knob_low|rib]  -> cad/out/knob*.step|stl (already in print orientation), renders,
      clearance tables (no argument: everything; rib: ribbed tall knobs + rib gauge)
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
BLADE_W, BLADE_T = 1.99, 1.30   # blade cross-section, measured by Ian with calipers 2026-11-29
TIP_Z = 6.7                     # MEASURE untrimmed blade tip above the frame top (photo: ~6.7)
TIP_Z_LOW = 3.1                 # MEASURE trimmed blade tip above the frame top (cut TIP_Z - TIP_Z_LOW off)
PIVOT_Z = -5.0                  # MEASURE gimbal centre, ~3 mm under the module plate
TILT = 25.0                     # MEASURE max stick deflection, deg
PRESS = 0.6                     # MEASURE push-switch travel (typ. 0.3-0.5) + margin
MIN_CLEAR = 0.5                 # required clearance at full tilt + full press

# ------------------------------------------------------------------------ knob
SOCKET_CLR = 0.15               # socket = blade + this (each dimension, total)
VARIANTS = {"tight": 0.05, "std": 0.15, "loose": 0.25}   # first print: all loose on Ian's Neptune 2
# Ribbed tall knobs (second fit set, after the first print): the gauge's -0.05 socket was closest but
# still loose, so the socket is blade - 0.05 and two crush ribs per long wall give the grip.
RIB_BASE_CLR = -0.05
RIB_VARIANTS = {"rib1": 0.10, "rib2": 0.15, "rib3": 0.20}   # rib height, mm proud of the long wall
CORNER_RELIEF_D = 0.5           # round reliefs in the socket corners (sharp blade corners)
MOUTH_CHAMFER = 0.35             # 45 deg lead-in at the socket opening (eats the first-layer squish)
RIB_R = 0.3                     # crush rib: vertical half-round of this radius
ROOF_H = 0.3                    # 45 deg chamfered roof above the seat instead of a flat bridge
BOSS_CHAMFER = 0.3


class Spec:
    """One knob size. Heights are installed (Z = 0 frame top, stick at rest)."""

    def __init__(self, name, tip_z, floor, r_top, dish_r, dish_depth, edge_h, cone_angle, boss_r,
                 ridge_r, ridge_w, ridge_h, flutes, flute_d, flute_depth, top_fillet, low_mark=False):
        self.name, self.tip_z, self.floor, self.r_top = name, tip_z, floor, r_top
        self.dish_r, self.dish_depth, self.edge_h = dish_r, dish_depth, edge_h
        self.cone_angle, self.boss_r = cone_angle, boss_r
        self.ridge_r, self.ridge_w, self.ridge_h = ridge_r, ridge_w, ridge_h
        self.flutes, self.flute_d, self.flute_depth = flutes, flute_d, flute_depth
        self.top_fillet, self.low_mark = top_fillet, low_mark
        self.dish_z = tip_z + floor                                     # dish centre
        self.top_z = self.dish_z + dish_depth                           # rim
        self.edge_z = self.top_z - edge_h                               # disc underside edge
        self.boss_z = self.edge_z - (r_top - boss_r) * math.tan(math.radians(cone_angle))
        self.dish_sphere = (dish_r ** 2 + dish_depth ** 2) / (2 * dish_depth)

    def profile(self):
        """Outer half-profile (r, z) of the knob body, before the dish."""
        c = BOSS_CHAMFER
        return [(0, self.boss_z), (self.boss_r - c, self.boss_z), (self.boss_r, self.boss_z + c),
                (self.r_top, self.edge_z), (self.r_top, self.top_z), (0, self.top_z)]

    def dish_zr(self, r):
        return self.top_z - self.dish_depth + self.dish_sphere - math.sqrt(self.dish_sphere ** 2 - r ** 2)


# Tall: sits on the untrimmed blade. 16 mm disc, 48 deg cone.
TALL = Spec("knob", TIP_Z, floor=1.0, r_top=8.0, dish_r=6.4, dish_depth=0.7, edge_h=1.3, cone_angle=48.0,
            boss_r=2.8, ridge_r=(2.2, 4.2), ridge_w=0.7, ridge_h=0.3, flutes=24, flute_d=1.2, flute_depth=0.35,
            top_fillet=0.9)
# Low: sits on a blade trimmed to TIP_Z_LOW. 11.2 mm disc, 45 deg cone (steepest that still prints
# unsupported; the module plate under the narrow bottom and the 2.5 mm socket engagement set its size).
LOW = Spec("knob_low", TIP_Z_LOW, floor=0.9, r_top=5.6, dish_r=4.3, dish_depth=0.5, edge_h=0.6, cone_angle=45.0,
           boss_r=2.3, ridge_r=(1.5, 2.9), ridge_w=0.6, ridge_h=0.25, flutes=18, flute_d=1.0, flute_depth=0.3,
           top_fillet=0.5, low_mark=True)


def frustum(a1, b1, z1, a2, b2, z2):
    """Rectangular frustum: a1 x b1 at z1 lofted to a2 x b2 at z2."""
    with BuildPart() as bp:
        with BuildSketch(Plane.XY.offset(z1)):
            Rectangle(a1, b1)
        with BuildSketch(Plane.XY.offset(z2)):
            Rectangle(a2, b2)
        loft()
    return bp.part


def socket_cutter(w, t, z0, seat, mouth_r, up=True, rib=0.0):
    """Blade socket of w x t from the opening at z0 to the seat (the blade tip rests here).
    Corner reliefs keep FDM-rounded corners off the blade's sharp edges. Beyond the seat a
    ROOF_H x 45 deg chamfered roof replaces a flat bridge (no sag that could stop the blade).
    At the opening a MOUTH_CHAMFER x 45 deg lead-in, clipped to mouth_r so the wall stays solid,
    takes up the first-layer squish (elephant's foot). up=False: socket opens upward from seat.
    rib > 0: two crush ribs on each long wall standing rib mm proud, from the top of the lead-in to
    the seat; the blade's broad faces crush them for the grip."""
    s = 1 if up else -1
    depth = abs(seat - z0)
    zc = (z0 + seat) / 2 - s * 0.5
    cut = Pos(0, 0, zc) * Box(w, t, depth + 1)
    for sx in (-1, 1):
        for sy in (-1, 1):
            cut += Pos(sx * (w / 2 - 0.1), sy * (t / 2 - 0.1), zc) * Cylinder(CORNER_RELIEF_D / 2, depth + 1)
    r = ROOF_H
    cut += frustum(w, t, seat, w - 2 * r, t - 2 * r, seat + s * r)
    m = MOUTH_CHAMFER
    mouth = frustum(w + 2 * m, t + 2 * m, z0 - s * 0.01, w, t, z0 + s * m)
    cut += mouth & Pos(0, 0, z0) * Cylinder(mouth_r, 2 * m + 0.1)
    if rib > 0:
        h = depth - m
        zr = (z0 + s * m + seat) / 2
        for sy in (-1, 1):
            for x in (-w / 4, w / 4):
                cut -= Pos(x, sy * (t / 2 + RIB_R - rib), zr) * Cylinder(RIB_R, h)
    return cut


def make_knob(sp, clr=SOCKET_CLR, marks=0, rib=0.0, grooves=0):
    with BuildSketch(Plane.XZ) as sk:
        Polygon(*sp.profile(), align=None)
    body = revolve(sk.sketch, Axis.Z)
    body = fillet(body.edges().filter_by(GeomType.CIRCLE).group_by(Axis.Z)[-1], sp.top_fillet)

    # dish, then raised rings that follow it
    body -= Pos(0, 0, sp.dish_z + sp.dish_sphere) * Sphere(sp.dish_sphere)
    for r in sp.ridge_r:
        z = sp.dish_zr(r) - sp.ridge_w / 2 + sp.ridge_h
        with BuildSketch(Plane.XZ) as rs:
            with Locations((r, z)):
                Circle(sp.ridge_w / 2)
        body += revolve(rs.sketch, Axis.Z)

    # fluted edge
    for i in range(sp.flutes):
        a = 2 * math.pi * i / sp.flutes
        rr = sp.r_top + sp.flute_d / 2 - sp.flute_depth
        body -= Pos(rr * math.cos(a), rr * math.sin(a), (sp.edge_z + sp.top_z) / 2 + 0.5) * Cylinder(
            sp.flute_d / 2, sp.top_z - sp.edge_z + 1.0)

    # socket: blind, seat = blade tip, corner reliefs, 45 deg roof, lead-in chamfer at the bed
    body -= socket_cutter(BLADE_W + clr, BLADE_T + clr, sp.boss_z, sp.tip_z, sp.boss_r - BOSS_CHAMFER - 0.45,
                          rib=rib)

    # size marks: 1-3 dimples on the underside cone
    rm = 5.6 if not sp.low_mark else (sp.boss_r + sp.r_top) / 2
    zm = sp.boss_z + (rm - sp.boss_r) * math.tan(math.radians(sp.cone_angle))
    for i in range(marks):
        a = math.radians(90 + (i - (marks - 1) / 2) * (14 if not sp.low_mark else 22))
        body -= Pos(rm * math.cos(a), rm * math.sin(a), zm) * Sphere(0.45 if not sp.low_mark else 0.35)
    # ribbed knobs: 1-3 short radial grooves on the underside cone instead of dimples
    for i in range(grooves):
        a = 90 + (i - (grooves - 1) / 2) * 14
        body -= Rot(0, 0, a) * Pos(rm, 0, zm) * Box(2.0, 0.5, 0.8)
    # low knob: a V notch across the rim (opposite the dimples) so it can't be mixed up with the tall one
    if sp.low_mark:
        body -= Pos(0, -sp.r_top, sp.top_z) * Rot(0, 45, 0) * Box(0.9, 3.0, 0.9)
    return body


def make_gauge():
    """Socket gauge: one bar, six sockets from -0.05 to +0.40 over the nominal blade."""
    clrs = [-0.05, 0.05, 0.10, 0.15, 0.25, 0.40]
    pitch, h = 5.0, 6.0
    bar = Pos(0, 0, h / 2) * Box(pitch * len(clrs) + 2, 6.0, h)
    bar = fillet(bar.edges().filter_by(Axis.Z), 1.0)
    for i, c in enumerate(clrs):
        x = (i - (len(clrs) - 1) / 2) * pitch
        w, t = BLADE_W + c, BLADE_T + c
        bar -= Pos(x, 0, 0) * socket_cutter(w, t, h, 1.0, 2.4, up=False)   # 5 mm deep, open at the top
        for k in range(i + 1):                                   # i+1 notches on the front face
            bar -= Pos(x + (k - i / 2) * 0.7, -3.0, h - 0.6) * Box(0.35, 0.8, 1.4)
    return bar, clrs


def make_rib_gauge():
    """Crush-rib gauge: six sockets at RIB_BASE_CLR with ribs 0 .. 0.25 mm proud (1..6 notches).
    Sockets 3, 4, 5 match the ribbed knobs 1, 2, 3."""
    ribs = [0.0, 0.05, 0.10, 0.15, 0.20, 0.25]
    pitch, h = 5.0, 6.0
    bar = Pos(0, 0, h / 2) * Box(pitch * len(ribs) + 2, 6.0, h)
    bar = fillet(bar.edges().filter_by(Axis.Z), 1.0)
    w, t = BLADE_W + RIB_BASE_CLR, BLADE_T + RIB_BASE_CLR
    for i, r in enumerate(ribs):
        x = (i - (len(ribs) - 1) / 2) * pitch
        bar -= Pos(x, 0, 0) * socket_cutter(w, t, h, 1.0, 2.4, up=False, rib=r)
        for k in range(i + 1):
            bar -= Pos(x + (k - i / 2) * 0.7, -3.0, h - 0.6) * Box(0.35, 0.8, 1.4)
    return bar, ribs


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


def check(sp, knob_stl):
    import trimesh
    m = trimesh.load(knob_stl)
    m.apply_translation([0, 0, sp.boss_z])                       # back to installed height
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
    print(f"blade tip may be up to {dz - 0.1:.1f} mm lower than {sp.tip_z} before it fails")
    return rows, pts, tmax - 0.5, emax - 0.1


# --------------------------------------------------------------------- renders
def section_outline(sp):
    """Closed 2D outline (x, z) of the knob in a plane through its axis."""
    half = [(r, z) for r, z in sp.profile()[1:-1]]
    dish = [(r, sp.dish_zr(r)) for r in np.linspace(sp.dish_r, 0, 25)]
    right = half + [(sp.dish_r, sp.top_z)] + dish
    left = [(-x, z) for x, z in reversed(right)]
    return np.array([(0, sp.boss_z)] + right + left[1:])


def render_clearance(sp, path, rows, tmax):
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    from matplotlib.patches import Polygon as MPoly

    fig, axs = plt.subplots(1, 3, figsize=(16, 5.6))
    r0 = JOY_HOLE_D / 2
    states = [(0, 0, "at rest"), (0, PRESS, f"pressed {PRESS} mm"), (TILT, PRESS, f"{TILT:.0f} deg tilt + pressed")]
    outline = section_outline(sp)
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
        blade = np.array([(-BLADE_W / 2, PIVOT_Z), (BLADE_W / 2, PIVOT_Z), (BLADE_W / 2, sp.tip_z), (-BLADE_W / 2, sp.tip_z)])
        ax.add_patch(MPoly((blade - piv) @ R.T + piv - [0, press], closed=True, fc="#ccc", ec="k"))
        ax.plot(*piv, "k+", ms=10)
        c = next(cc for t, p, cc in rows if t == tilt and p == press)
        ax.set_title(f"{title}\nmin clearance {c:.2f} mm")
        ax.set_xlim(-14, 14)
        ax.set_ylim(-6, 11)
        ax.set_aspect("equal")
        ax.axhline(0, color="#999", lw=0.5)
        ax.grid(alpha=0.2)
    fig.suptitle(f"{sp.name}: knob in the frame hole (section through the stick, mm; Z=0 frame top). "
                 f"Clears >= {MIN_CLEAR} mm up to {tmax:.1f} deg + {PRESS} mm press", fontsize=11)
    fig.tight_layout()
    fig.savefig(path, dpi=130)


def render_views(sp, path, knob_stl, frame_stl=None, frame_top=None, joy_x=None):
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
    knob.apply_translation([0, 0, sp.boss_z])                    # back to installed height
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
        blade = trimesh.creation.box([BLADE_W, BLADE_T, sp.tip_z - MODULE_TOP])
        blade.apply_translation([0, 0, (sp.tip_z + MODULE_TOP) / 2])
    for i, (title, elev, azim) in enumerate(panels):
        ax = fig.add_subplot(rows, cols, i + 1, projection="3d")
        if frame is None or i < 2:
            draw(ax, [(knob, "#2a6fdb")])
            lim = 9
            ax.set_zlim(sp.boss_z - 1, sp.boss_z + 2 * lim - 1)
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


def report(sp):
    print(f"{sp.name}: D {2 * sp.r_top:.1f} mm, rim {sp.top_z:.2f} / dish centre {sp.dish_z:.2f} above the frame top, "
          f"bottom of cone {sp.boss_z:.2f}, overall height {sp.top_z - sp.boss_z:.2f}")
    print(f"  socket {BLADE_W}+c x {BLADE_T}+c, engagement {sp.tip_z - sp.boss_z:.2f}; variants {VARIANTS}")


if __name__ == "__main__":
    import sys
    import concept_c as cc
    here = Path(__file__).parent
    out = here / "out"
    out.mkdir(exist_ok=True)
    specs = [s for s in (TALL, LOW) if len(sys.argv) < 2 or s.name in sys.argv[1:]]
    for sp in specs:
        report(sp)
        for i, (name, c) in enumerate(VARIANTS.items()):
            k = Pos(0, 0, -sp.boss_z) * make_knob(sp, c, marks=i + 1)   # print orientation: socket on the bed
            stem = sp.name if name == "std" else f"{sp.name}_{name}"
            print(f"  {stem}: clr {c:.2f}", "valid" if k.is_valid else "INVALID", f"vol={k.volume:.0f} mm3")
            export_step(k, str(out / f"{stem}.step"))
            export_stl(k, str(out / f"{stem}.stl"), tolerance=0.01, angular_tolerance=0.1)
        stl = str(out / f"{sp.name}.stl")
        rows, pts, tmax, emax = check(sp, stl)
        render_clearance(sp, out / f"{sp.name}_clearance.png", rows, tmax)
        render_views(sp, out / f"{sp.name}_preview.png", stl)
        render_views(sp, out / f"{sp.name}_on_frame.png", stl, str(out / "concept_c_frame.stl"), cc.H, cc.JOY_X)
    if len(sys.argv) < 2 or "rib" in sys.argv[1:]:
        for i, (name, r) in enumerate(RIB_VARIANTS.items()):
            k = Pos(0, 0, -TALL.boss_z) * make_knob(TALL, RIB_BASE_CLR, rib=r, grooves=i + 1)
            print(f"  knob_{name}: socket {BLADE_W + RIB_BASE_CLR:.2f} x {BLADE_T + RIB_BASE_CLR:.2f}, ribs {r:.2f}"
                  f" proud (gap at the ribs {BLADE_T + RIB_BASE_CLR - 2 * r:.2f})",
                  "valid" if k.is_valid else "INVALID", f"vol={k.volume:.0f} mm3")
            export_step(k, str(out / f"knob_{name}.step"))
            export_stl(k, str(out / f"knob_{name}.stl"), tolerance=0.01, angular_tolerance=0.1)
        gauge, ribs = make_rib_gauge()
        print("rib gauge ribs (notches 1..6):", ribs, "valid" if gauge.is_valid else "INVALID")
        export_step(gauge, str(out / "knob_rib_gauge.step"))
        export_stl(gauge, str(out / "knob_rib_gauge.stl"), tolerance=0.01, angular_tolerance=0.1)
    if len(sys.argv) < 2:
        gauge, clrs = make_gauge()
        print("socket gauge clearances (notches 1..6):", clrs, "valid" if gauge.is_valid else "INVALID")
        export_step(gauge, str(out / "knob_socket_gauge.step"))
        export_stl(gauge, str(out / "knob_socket_gauge.stl"), tolerance=0.01, angular_tolerance=0.1)
