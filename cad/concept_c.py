"""
Ink Handheld - Concept C "Split Clamshell" enclosure (build123d).

Two printed parts:
  tub   - back half: XIAO + camera + LiPo, display posts, screw posts.
  frame - front half: display window, joystick (rotated 90 deg left, pads inward),
          screw bosses with heat-set inserts.

Coordinates (mm): X = long axis (left -> right as held, display left, joystick right),
Y = short axis (+Y = TOP edge, where USB-C and microSD exit), Z = thickness
(Z = 0 is the back face, front face at Z = H).

Run:  python concept_c.py   -> writes STEP + STL into ./out
Every value marked MEASURE was estimated from photos; check with calipers.
"""
from pathlib import Path
from build123d import *

# ---------------------------------------------------------------- parameters
WALL = 2.0
FLOOR = 2.0
CLR = 0.25                      # general fit clearance per side

# Display: WeAct 3.7" (GDEY037T03), hole pattern taken from the v0.6 CAD
DISP_HOLES = [(-50.0, 24.15), (-50.0, -24.15), (50.9, 24.15), (50.9, -24.15)]
DISP_CX = 0.45                  # centre of hole pattern
DISP_L, DISP_W = 104.5, 57.5    # MEASURE board outline
DISP_PCB_T = 1.2                # MEASURE board thickness
DISP_PANEL_T = 1.2              # MEASURE glass panel thickness on the front
DISP_HOLE_D = 3.0               # MEASURE board hole; pin is 0.3 smaller
AA_L, AA_W = 81.12, 47.32       # active area (datasheet)
AA_OFFSET_X = -6.5              # MEASURE active-area centre vs board centre (FPC end is +X)
WINDOW_MARGIN = 1.0             # window grows this much per side beyond active area

# XIAO ESP32S3 Sense + OV3660, lying camera-down, USB-C pointing +Y (top edge)
XIAO_X = 13.0                   # centre X
XIAO_L, XIAO_W = 21.0, 17.8
USB_OVERHANG = 1.3              # MEASURE USB-C shell beyond board edge
USB_RECESS = 0.3                # receptacle face sits this far behind outer wall
XIAO_STACK = 13.0               # MEASURE camera body face -> top of XIAO shield can
CAM_BODY = 8.5                  # MEASURE OV3660 square body
CAM_FROM_USB_EDGE = 5.5         # MEASURE lens centre from USB-end board edge
CAM_POCKET_DEPTH = 1.0          # camera body sinks this far into the floor
LENS_BORE_D = 7.2               # MEASURE lens barrel + clearance
USB_SLOT = (9.4, 3.6)           # width, height
USB_H = 3.3                     # receptacle height above main-board top surface
SD_SLOT_W = 12.6
SD_Z0, SD_Z1 = 3.0, 5.5         # MEASURE card slot Z range (from back face)
DISPLAY_GAP = 1.0               # XIAO top -> display back (room for adhesive foam)

# LiPo XY 103450: 50 x 34 x 10, wires leave the +X short end toward the XIAO
BATT_L, BATT_W, BATT_T = 50.0, 34.0, 10.0
BATT_X1 = 0.0                   # +X end of the battery
BATT_FOAM = 0.8                 # per-side gap for adhesive foam
BATT_WALL_H = 7.0               # bay wall height above the floor (cell is 10)
BATT_WIRE_GAP = 10.0            # opening in the +X wall for the leads
XIAO_RAIL_H = 6.0               # cradle rail height above the floor (stays below the edge-pad wires)
RELIEF_Z0 = 4.0                 # wall relief for the XIAO end starts above the R5 back fillet

# Joystick module, rotated 90 deg left: holes 26 (X) x 20 (Y), pads face -X
JOY_X = 68.0                    # stick centre
JOY_HOLES = (26.0, 20.0)
JOY_PCB = (32.0, 27.0)          # MEASURE
JOY_PCB_OFFSET_X = -2.5         # MEASURE board centre vs hole centre (pads side is -X)
JOY_PCB_T = 1.6
JOY_BODY_H = 11.0               # MEASURE PCB top -> top of the stick housing
JOY_HOLE_D = 18.0               # opening in the front plate

# Heat-set inserts (see the doc table). Default M2 x 3.
INSERT_HOLE_D = 3.2
INSERT_DEPTH = 4.5
SCREW_CLEAR_D = 2.4
SCREW_HEAD_D, SCREW_HEAD_H = 4.2, 2.5

PLATE_T = 1.5                   # front face thickness over the display
R_BACK = 5.0                    # pebble back edge
R_FRONT = 1.5
LIP_H, LIP_T = 1.2, 1.0         # alignment lip on top of the tub wall

# --------------------------------------------------------------- derived stack
XIAO_TOP = FLOOR - CAM_POCKET_DEPTH + XIAO_STACK
DISP_BACK = XIAO_TOP + DISPLAY_GAP
PLATE_Z = DISP_BACK + DISP_PCB_T + DISP_PANEL_T      # inner face of front plate
H = PLATE_Z + PLATE_T
USB_Z0 = XIAO_TOP - USB_H                            # main board top surface
USB_ZC = USB_Z0 + USB_SLOT[1] / 2
S = round(USB_ZC, 2)                                 # seam through the USB-C centre
JOY_PCB_TOP = PLATE_Z - 0.5 - JOY_BODY_H

# Outline
W = DISP_W + 2 * CLR + 2 * WALL                      # 62.0
XL = -61.5
XR = 86.6
R_LEFT = 8.0
R_RIGHT = 17.5

XIAO_EDGE_Y = W / 2 - USB_RECESS - USB_OVERHANG      # board edge at the USB end
XIAO_Y0 = XIAO_EDGE_Y - XIAO_L
CAM_Y = XIAO_EDGE_Y - CAM_FROM_USB_EDGE

FRAME_SCREWS = [(-56.5, 14.0), (-56.5, -14.0), (76.0, 22.0), (76.0, -22.0)]


def outline(off=0.0):
    with BuildSketch() as s:
        with Locations(((XL + XR) / 2, 0)):
            Rectangle(XR - XL, W)
        fillet(s.vertices().filter_by(lambda v: v.X < 0), R_LEFT)
        fillet(s.vertices().filter_by(lambda v: v.X > 0), R_RIGHT)
        if off:
            offset(amount=off, mode=Mode.REPLACE)
    return s.sketch


def slab(sk, z0, z1):
    return Pos(0, 0, z0) * extrude(sk, z1 - z0)


def box(x0, x1, y0, y1, z0, z1):
    return Pos((x0 + x1) / 2, (y0 + y1) / 2, (z0 + z1) / 2) * Box(x1 - x0, y1 - y0, z1 - z0)


def cyl(x, y, r, z0, z1):
    return Pos(x, y, (z0 + z1) / 2) * Cylinder(r, z1 - z0)


def wall_slot(x, zc, w, h, y=W / 2):
    """Rounded slot through the +Y wall."""
    sk = SlotOverall(w, h)
    return Pos(x, y, zc) * Rot(90, 0, 0) * extrude(sk, WALL * 3, both=True)


def ring(z0, z1, o_out, o_in):
    return slab(outline(o_out), z0, z1) - slab(outline(o_in), z0, z1)


# ------------------------------------------------------------------------ tub
def make_tub():
    outer = extrude(outline(), S)
    outer = fillet(outer.edges().group_by(Axis.Z)[0], R_BACK)
    inner = slab(outline(-WALL), FLOOR, S + 1)
    inner = fillet(inner.edges().group_by(Axis.Z)[0], R_BACK - WALL)
    tub = outer - inner

    # alignment lip on the inner half of the wall
    tub += ring(S, S + LIP_H, -(WALL - LIP_T), -WALL)
    for x, y in FRAME_SCREWS:                       # notch the lip around frame bosses
        tub -= cyl(x, y, 3.5 + 0.2, S + 0.01, S + LIP_H + 1)

    # display posts with locating pins
    for x, y in DISP_HOLES:
        tub += cyl(x, y, 3.0, FLOOR - 0.5, DISP_BACK)
        tub += cyl(x, y, (DISP_HOLE_D - 0.3) / 2, DISP_BACK, DISP_BACK + DISP_PCB_T - 0.1)

    # frame screw posts: clearance + counterbore from the back
    for x, y in FRAME_SCREWS:
        tub += cyl(x, y, 3.5, FLOOR - 0.5, S)
        tub -= cyl(x, y, SCREW_CLEAR_D / 2, -1, S + 1)
        tub -= cyl(x, y, SCREW_HEAD_D / 2, -1, SCREW_HEAD_H)

    # LiPo bay: continuous wall on all four sides, wire gap in the +X end.
    # BATT_FOAM per side leaves room for adhesive foam on the cell.
    g = BATT_FOAM
    bx0, bx1 = BATT_X1 - BATT_L - g, BATT_X1 + g
    by0, by1 = -BATT_W / 2 - g, BATT_W / 2 + g
    t, hz = 1.2, FLOOR + BATT_WALL_H
    bay = box(bx0 - t, bx1 + t, by0 - t, by1 + t, FLOOR - 0.5, hz) - box(bx0, bx1, by0, by1, FLOOR - 1, hz + 1)
    bay -= box(bx1 - 1, bx1 + t + 1, -BATT_WIRE_GAP / 2, BATT_WIRE_GAP / 2, FLOOR, hz + 1)
    tub += bay

    # XIAO cradle: side rails with a wire gap + crush ribs, split end stop
    hx = XIAO_W / 2 + 0.2
    rail_top = FLOOR + XIAO_RAIL_H
    for sx in (-1, 1):
        x_in = XIAO_X + sx * hx
        xa, xb = sorted((x_in, x_in + sx * 1.2))
        for ya, yb in ((XIAO_Y0 - 0.2, XIAO_Y0 + 6), (XIAO_Y0 + 13, W / 2 - WALL)):
            tub += box(xa, xb, ya, yb, FLOOR - 0.5, rail_top)
            ym = (ya + yb) / 2
            ra, rb = sorted((x_in, x_in - sx * 0.4))
            tub += box(ra, rb, ym - 0.5, ym + 0.5, FLOOR, rail_top)    # crush rib
    ye = XIAO_Y0 - 0.2
    for xa, xb in ((XIAO_X - hx - 1.2, XIAO_X - 4), (XIAO_X + 4, XIAO_X + hx + 1.2)):
        tub += box(xa, xb, ye - 1.2, ye, FLOOR - 0.5, rail_top)

    # camera pocket, lens bore, outer chamfer
    c = CAM_BODY / 2 + 0.2
    tub -= box(XIAO_X - c, XIAO_X + c, CAM_Y - c, CAM_Y + c, FLOOR - CAM_POCKET_DEPTH, FLOOR + 1)
    tub -= cyl(XIAO_X, CAM_Y, LENS_BORE_D / 2, -1, FLOOR)
    tub -= Pos(XIAO_X, CAM_Y, 0) * Cone(LENS_BORE_D / 2 + 1.2, LENS_BORE_D / 2, 1.2,
                                        align=(Align.CENTER, Align.CENTER, Align.MIN))

    return tub


# ---------------------------------------------------------------------- frame
def make_frame():
    outer = slab(outline(), S, H)
    outer = fillet(outer.edges().group_by(Axis.Z)[-1], R_FRONT)
    frame = outer - slab(outline(-WALL), S - 1, PLATE_Z)
    # recess for the tub lip (+0.15 clearance)
    frame -= ring(S - 1, S + LIP_H + 0.15, -(WALL - LIP_T) + 0.15, -WALL - 1)

    # display window with a 45 deg bezel chamfer
    wx = DISP_CX + AA_OFFSET_X
    wl, ww = AA_L + 2 * WINDOW_MARGIN, AA_W + 2 * WINDOW_MARGIN
    frame -= box(wx - wl / 2, wx + wl / 2, -ww / 2, ww / 2, PLATE_Z - 1, H + 1)
    ch = 1.0
    with BuildPart() as bev:
        with BuildSketch(Plane.XY.offset(H - ch)) as a:
            with Locations((wx, 0)):
                Rectangle(wl, ww)
        with BuildSketch(Plane.XY.offset(H + 0.01)) as b:
            with Locations((wx, 0)):
                Rectangle(wl + 2 * ch, ww + 2 * ch)
        loft()
    frame -= bev.part

    # pressure nubs over the display corner tabs
    for x, y in DISP_HOLES:
        nub = cyl(x, y, 3.0, DISP_BACK + DISP_PCB_T + 0.1, PLATE_Z + 0.01)
        nub -= cyl(x, y, DISP_HOLE_D / 2 + 0.2, DISP_BACK, PLATE_Z)
        frame += nub

    # joystick opening + chamfer
    frame -= cyl(JOY_X, 0, JOY_HOLE_D / 2, PLATE_Z - 1, H + 1)
    frame -= Pos(JOY_X, 0, H - 1.0) * Cone(JOY_HOLE_D / 2, JOY_HOLE_D / 2 + 1.0, 1.01,
                                           align=(Align.CENTER, Align.CENTER, Align.MIN))

    # joystick bosses (insert from below, screw from the PCB side)
    hx, hy = JOY_HOLES[0] / 2, JOY_HOLES[1] / 2
    for sx in (-1, 1):
        for sy in (-1, 1):
            x, y = JOY_X + sx * hx, sy * hy
            boss = cyl(x, y, 2.8, JOY_PCB_TOP, PLATE_Z + 0.01)
            # keep clear of the display board edge above DISP_BACK
            dx = DISP_CX + DISP_L / 2 + CLR + 0.2
            boss -= box(dx - 10, dx, y - 5, y + 5, DISP_BACK - 0.3, PLATE_Z + 1)
            frame += boss
            frame -= cyl(x, y, INSERT_HOLE_D / 2, JOY_PCB_TOP - 1, JOY_PCB_TOP + INSERT_DEPTH)

    # frame screw bosses down to the seam
    for x, y in FRAME_SCREWS:
        frame += cyl(x, y, 3.5, S + 0.05, PLATE_Z + 0.01)
        frame -= cyl(x, y, INSERT_HOLE_D / 2, S - 1, S + INSERT_DEPTH)

    return frame


def ports(part):
    """USB-C + microSD window in the +Y wall and the XIAO edge relief."""
    part -= wall_slot(XIAO_X, USB_ZC, *USB_SLOT)
    part -= wall_slot(XIAO_X, (SD_Z0 + SD_Z1) / 2, SD_SLOT_W, SD_Z1 - SD_Z0 + 0.6)
    # fingernail scoop under the card
    part -= Pos(XIAO_X, W / 2 + 4.0, (SD_Z0 + SD_Z1) / 2 - 1.0) * Sphere(5.0)
    # XIAO end face sits 0.45 mm into the wall: relief slot open to the seam
    part -= box(XIAO_X - XIAO_W / 2 - 0.3, XIAO_X + XIAO_W / 2 + 0.3,
                W / 2 - WALL - 0.5, XIAO_EDGE_Y + 0.6, RELIEF_Z0, XIAO_TOP + 0.3)
    return part


def report():
    print(f"overall  {XR - XL:.1f} x {W:.1f} x {H:.1f} mm")
    print(f"seam S={S:.2f}  xiao top={XIAO_TOP:.2f}  display back={DISP_BACK:.2f}  plate={PLATE_Z:.2f}")
    print(f"joystick PCB top={JOY_PCB_TOP:.2f} (bottom {JOY_PCB_TOP - JOY_PCB_T:.2f})")
    print(f"frame screws: M2 x {round(S - SCREW_HEAD_H + INSERT_DEPTH - 0.5)} (cap head)")
    print(f"joystick screws: M2 x {int(JOY_PCB_T + INSERT_DEPTH - 0.5)}")


if __name__ == "__main__":
    out = Path(__file__).parent / "out"
    out.mkdir(exist_ok=True)
    tub = ports(make_tub())
    frame = ports(make_frame())
    report()
    for name, p in (("concept_c_tub", tub), ("concept_c_frame", frame)):
        print(name, "valid" if p.is_valid else "INVALID", f"vol={p.volume:.0f} mm3")
        export_step(p, str(out / f"{name}.step"))
        export_stl(p, str(out / f"{name}.stl"), tolerance=0.02, angular_tolerance=0.2)
    asm = Compound(label="concept_c", children=[tub, frame])
    export_step(asm, str(out / "concept_c_assembly.step"))
