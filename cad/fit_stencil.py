"""
Fit-check stencil for Concept C: single-line walls only, no plate. It stays on the
print bed and the parts are set straight down inside the outlines.

Top group    = COVER layout (display): case outline, display board outline, 4 pins for
               the display holes, tick marks just outside the board that show where the
               window edges fall, and the joystick opening circle.
               Place the display FACE UP on the pins; the active area should line up
               with the tick marks.
Bottom group = TUB layout: case outline, top inner-wall line (XIAO USB end touches it),
               battery bay, XIAO footprint, camera square + lens circle, joystick PCB
               outline with 4 pins, screw and display post circles.
Plus one small M2 insert test boss.

All positions come from concept_c.py.
"""
from pathlib import Path
from build123d import *
import concept_c as c

LINE = 0.45          # one extrusion wide
H = 1.0              # wall height (5 layers at 0.2)
PIN_H = 2.0


def ring_outline(off=0.0):
    return c.slab(c.outline(off), 0, H) - c.slab(c.outline(off - LINE), -1, H + 1)


def rect_ring(x0, x1, y0, y1):
    """Wall whose INNER edge is the given rectangle."""
    return (c.box(x0 - LINE, x1 + LINE, y0 - LINE, y1 + LINE, 0, H)
            - c.box(x0, x1, y0, y1, -1, H + 1))


def circle_ring(x, y, r_in):
    return c.cyl(x, y, r_in + LINE, 0, H) - c.cyl(x, y, r_in, -1, H + 1)


def pin(x, y, d):
    return c.cyl(x, y, d / 2, 0, PIN_H)


def stencil_cover():
    p = ring_outline()
    hl, hw = c.DISP_L / 2 + c.CLR, c.DISP_W / 2 + c.CLR
    bx0, bx1 = c.DISP_CX - hl, c.DISP_CX + hl
    p += rect_ring(bx0, bx1, -hw, hw)
    for x, y in c.DISP_HOLES:
        p += pin(x, y, c.DISP_HOLE_D - 0.3)
    # window edges as ticks just outside the board outline
    wx = c.DISP_CX + c.AA_OFFSET_X
    wl, ww = c.AA_L + 2 * c.WINDOW_MARGIN, c.AA_W + 2 * c.WINDOW_MARGIN
    t0, t1 = hw + 0.8, c.W / 2 + 4.0       # run past the case outline so they are easy to see
    for x in (wx - wl / 2, wx + wl / 2):
        for s in (-1, 1):
            ya, yb = sorted((s * t0, s * t1))
            p += c.box(x - LINE / 2, x + LINE / 2, ya, yb, 0, H)
    for y in (-ww / 2, ww / 2):
        p += c.box(bx1 + 0.8, bx1 + 4.0, y - LINE / 2, y + LINE / 2, 0, H)
    p += circle_ring(c.JOY_X, 0, c.JOY_HOLE_D / 2)
    return p


def stencil_tub():
    p = ring_outline()
    p += c.box(c.XIAO_X - 15, c.XIAO_X + 15, c.W / 2 - c.WALL - LINE, c.W / 2 - c.WALL, 0, H)
    g = c.BATT_FOAM
    p += rect_ring(c.BATT_X1 - c.BATT_L - g, c.BATT_X1 + g, -c.BATT_W / 2 - g, c.BATT_W / 2 + g)
    hx = c.XIAO_W / 2 + 0.2
    p += rect_ring(c.XIAO_X - hx, c.XIAO_X + hx, c.XIAO_Y0 - 0.2, c.XIAO_EDGE_Y)
    cb = c.CAM_BODY / 2 + 0.2
    p += rect_ring(c.XIAO_X - cb, c.XIAO_X + cb, c.CAM_Y - cb, c.CAM_Y + cb)
    p += circle_ring(c.XIAO_X, c.CAM_Y, c.LENS_BORE_D / 2)
    jx = c.JOY_X + c.JOY_PCB_OFFSET_X
    p += rect_ring(jx - c.JOY_PCB[0] / 2, jx + c.JOY_PCB[0] / 2, -c.JOY_PCB[1] / 2, c.JOY_PCB[1] / 2)
    for sx in (-1, 1):
        for sy in (-1, 1):
            p += pin(c.JOY_X + sx * c.JOY_HOLES[0] / 2, sy * c.JOY_HOLES[1] / 2, 2.6)
    for x, y in c.FRAME_SCREWS:
        p += circle_ring(x, y, 3.5)
    for x, y in c.DISP_HOLES:
        p += circle_ring(x, y, 3.0)
    return p


def insert_boss():
    b = c.cyl(0, 0, 2.8, 0, c.INSERT_DEPTH + 1.0)
    return b - c.cyl(0, 0, c.INSERT_HOLE_D / 2, 1.0, c.INSERT_DEPTH + 2)


if __name__ == "__main__":
    out = Path(__file__).parent / "out"
    out.mkdir(exist_ok=True)
    a, b = stencil_cover(), stencil_tub()
    both = Compound([a, Pos(0, -c.W - 6, 0) * b, Pos(c.XR + 10, -c.W / 2 - 3, 0) * insert_boss()])
    print("valid", a.is_valid, b.is_valid)
    export_stl(both, str(out / "fit_stencil.stl"), tolerance=0.01, angular_tolerance=0.1)
