"""
Fit-check stencils for Concept C. Two thin plates printed side by side:

A - COVER stencil: the cover's front face (display window + joystick hole cut through)
    with single-line ridges for the display board outline and pins for its 4 holes.
    Print as is (pins up). Flip it and lay it face-up on the display: the pins drop
    into the display holes, the ridges should hug the board edge, and the active area
    should sit centred in the window.

B - TUB stencil: the tub floor seen from the front. Single-line ridges for the battery
    bay, XIAO cradle (USB end against the top-edge line), joystick PCB, and screw posts.
    Lens hole cut through, 4 pins for the joystick PCB holes, and one full-size insert
    boss to test an M2 heat-set insert.

All positions come from concept_c.py, so a change there moves the stencil too.
"""
from pathlib import Path
from build123d import *
import concept_c as c

PLATE = 0.4          # 2 layers at 0.2
LINE = 0.45          # one extrusion wide
RIDGE = 0.8          # ridge height above the plate
PIN_H = 1.6


BAND = 3.0           # flat strip under each ridge (rest of the plate is open)


def band_rect(x0, x1, y0, y1, w_in=1.5, w_out=BAND):
    return (c.box(x0 - w_out, x1 + w_out, y0 - w_out, y1 + w_out, 0, PLATE)
            - c.box(x0 + w_in, x1 - w_in, y0 + w_in, y1 - w_in, -1, PLATE + 1))


def band_circle(x, y, r_in, w_out=BAND):
    return c.cyl(x, y, r_in + w_out, 0, PLATE) - c.cyl(x, y, max(r_in - 1.5, 0.01), -1, PLATE + 1)


def rib_x(y, x0=None, x1=None, w=2.5):
    return c.box(c.XL if x0 is None else x0, c.XR if x1 is None else x1, y - w / 2, y + w / 2, 0, PLATE)


def rib_y(x, w=2.5):
    return c.box(x - w / 2, x + w / 2, -c.W / 2, c.W / 2, 0, PLATE)


def open_plate(keep):
    """Plate limited to the outline band plus the given strips."""
    full = c.slab(c.outline(), 0, PLATE)
    band = full - c.slab(c.outline(-4.0), -1, PLATE + 1)
    return band + (full & keep)


def outline_ring(sk_outer_off, width=LINE, z0=PLATE, h=RIDGE):
    return c.slab(c.outline(sk_outer_off), z0, z0 + h) - c.slab(c.outline(sk_outer_off - width), z0 - 1, z0 + h + 1)


def rect_ring(x0, x1, y0, y1, width=LINE, z0=PLATE, h=RIDGE):
    """Ridge whose INNER edge is the given rectangle."""
    return (c.box(x0 - width, x1 + width, y0 - width, y1 + width, z0, z0 + h)
            - c.box(x0, x1, y0, y1, z0 - 1, z0 + h + 1))


def circle_ring(x, y, r_in, width=LINE, z0=PLATE, h=RIDGE):
    return c.cyl(x, y, r_in + width, z0, z0 + h) - c.cyl(x, y, r_in, z0 - 1, z0 + h + 1)


def label(txt, x, y, size=7):
    return Pos(x, y, PLATE) * extrude(Text(txt, size), 0.6)


def stencil_cover():
    wx = c.DISP_CX + c.AA_OFFSET_X
    wl, ww = c.AA_L + 2 * c.WINDOW_MARGIN, c.AA_W + 2 * c.WINDOW_MARGIN
    hl, hw = c.DISP_L / 2 + c.CLR, c.DISP_W / 2 + c.CLR
    keep = band_rect(wx - wl / 2, wx + wl / 2, -ww / 2, ww / 2, w_in=0, w_out=BAND)
    keep += band_rect(c.DISP_CX - hl, c.DISP_CX + hl, -hw, hw)
    keep += band_circle(c.JOY_X, 0, c.JOY_HOLE_D / 2)
    for x, y in c.DISP_HOLES:
        keep += c.cyl(x, y, 3.5, 0, PLATE)
    keep += rib_x(0) + rib_x(22, wx + wl / 2) + rib_x(-22, wx + wl / 2)
    p = open_plate(keep)
    # cut the window and joystick opening exactly as in the cover
    p -= c.box(wx - wl / 2, wx + wl / 2, -ww / 2, ww / 2, -1, 5)
    p -= c.cyl(c.JOY_X, 0, c.JOY_HOLE_D / 2, -1, 5)
    # display board outline (inner edge = board + clearance) and hole pins
    hl, hw = c.DISP_L / 2 + c.CLR, c.DISP_W / 2 + c.CLR
    p += rect_ring(c.DISP_CX - hl, c.DISP_CX + hl, -hw, hw)
    for x, y in c.DISP_HOLES:
        p += c.cyl(x, y, (c.DISP_HOLE_D - 0.3) / 2, PLATE, PLATE + PIN_H)
    # stencil is viewed after flipping onto the display: mirror so it reads correctly
    p += outline_ring(0)
    p = mirror(p, about=Plane.XZ)
    return p


def stencil_tub():
    g = c.BATT_FOAM
    hx = c.XIAO_W / 2 + 0.2
    jx = c.JOY_X + c.JOY_PCB_OFFSET_X
    keep = band_rect(c.BATT_X1 - c.BATT_L - g, c.BATT_X1 + g, -c.BATT_W / 2 - g, c.BATT_W / 2 + g)
    keep += band_rect(c.XIAO_X - hx, c.XIAO_X + hx, c.XIAO_Y0 - 0.2, c.XIAO_EDGE_Y)
    keep += c.cyl(c.XIAO_X, c.CAM_Y, c.CAM_BODY / 2 + 2.5, 0, PLATE)
    keep += band_rect(jx - c.JOY_PCB[0] / 2, jx + c.JOY_PCB[0] / 2, -c.JOY_PCB[1] / 2, c.JOY_PCB[1] / 2)
    keep += band_circle(c.JOY_X, 0, c.JOY_HOLE_D / 2)
    for sx in (-1, 1):
        for sy in (-1, 1):
            keep += c.cyl(c.JOY_X + sx * c.JOY_HOLES[0] / 2, sy * c.JOY_HOLES[1] / 2, 3.0, 0, PLATE)
    for x, y in list(c.FRAME_SCREWS) + list(c.DISP_HOLES):
        keep += band_circle(x, y, 3.0 if (x, y) in c.DISP_HOLES else 3.5)
    keep += c.cyl(33.0, -20.0, 5.0, 0, PLATE)
    keep += rib_x(0) + rib_x(-20) + rib_x(20) + rib_y(-30) + rib_y(33) + rib_y(-57)
    p = open_plate(keep)
    p += outline_ring(0)
    # top inner wall line: XIAO USB end should touch this
    p += c.box(c.XL + 10, c.XR - 10, c.W / 2 - c.WALL - LINE, c.W / 2 - c.WALL, PLATE, PLATE + RIDGE)
    # battery bay inner outline (+ foam gap)
    g = c.BATT_FOAM
    p += rect_ring(c.BATT_X1 - c.BATT_L - g, c.BATT_X1 + g, -c.BATT_W / 2 - g, c.BATT_W / 2 + g)
    # XIAO footprint
    hx = c.XIAO_W / 2 + 0.2
    p += rect_ring(c.XIAO_X - hx, c.XIAO_X + hx, c.XIAO_Y0 - 0.2, c.XIAO_EDGE_Y)
    # camera body square + lens hole through
    cb = c.CAM_BODY / 2 + 0.2
    p += rect_ring(c.XIAO_X - cb, c.XIAO_X + cb, c.CAM_Y - cb, c.CAM_Y + cb, h=0.4)
    p -= c.cyl(c.XIAO_X, c.CAM_Y, c.LENS_BORE_D / 2, -1, 5)
    # joystick PCB outline, hole pins, stick-opening circle
    jx = c.JOY_X + c.JOY_PCB_OFFSET_X
    p += rect_ring(jx - c.JOY_PCB[0] / 2, jx + c.JOY_PCB[0] / 2, -c.JOY_PCB[1] / 2, c.JOY_PCB[1] / 2)
    for sx in (-1, 1):
        for sy in (-1, 1):
            p += c.cyl(c.JOY_X + sx * c.JOY_HOLES[0] / 2, sy * c.JOY_HOLES[1] / 2, 1.3, PLATE, PLATE + PIN_H)
    p += circle_ring(c.JOY_X, 0, c.JOY_HOLE_D / 2, h=0.4)
    # screw posts and display posts as circles
    for x, y in c.FRAME_SCREWS:
        p += circle_ring(x, y, 3.5, h=0.4)
    for x, y in c.DISP_HOLES:
        p += circle_ring(x, y, 3.0, h=0.4)
    # one real insert boss to test an M2 heat-set insert
    bx, by = 33.0, -20.0
    p += c.cyl(bx, by, 2.8, PLATE, PLATE + c.INSERT_DEPTH + 1.0)
    p -= c.cyl(bx, by, c.INSERT_HOLE_D / 2, PLATE + 1.0, PLATE + c.INSERT_DEPTH + 2)
    return p


if __name__ == "__main__":
    out = Path(__file__).parent / "out"
    out.mkdir(exist_ok=True)
    a = stencil_cover()
    b = stencil_tub()
    both = Compound([a, Pos(0, -c.W - 8, 0) * b])
    print("A valid", a.is_valid, " B valid", b.is_valid)
    export_stl(both, str(out / "fit_stencil.stl"), tolerance=0.01, angular_tolerance=0.1)
    export_step(both, str(out / "fit_stencil.step"))
