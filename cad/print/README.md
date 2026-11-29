# Concept C print files (Elegoo Neptune 2, 0.4 mm nozzle, Elegoo PLA+ black)

| Part | File | Orientation | Layer | Time | Filament |
|---|---|---|---|---|---|
| Back tub | `InkHandheld_tub_Neptune2_PLA+_0.20mm.gcode` | Flat back on the bed | 0.20 mm | ~2 h 56 min | 34.7 g |
| Front frame | `InkHandheld_frame_Neptune2_PLA+_0.16mm.gcode` | Face down on the bed, bosses up | 0.16 mm | ~1 h 31 min | 13.8 g |

Copy a `.gcode` to the SD card and print it. The `.3mf` files open in OrcaSlicer with the same
settings for tweaking. The `*_face-down` / `*_back-down` STLs are already oriented for printing.

Profiles: OrcaSlicer's official Elegoo presets, flattened from the OrcaSlicer repo
(`Elegoo Neptune 2 0.4 nozzle`, `0.20mm Standard` / `0.16mm Optimal @Elegoo Neptune 0.4 nozzle`,
`Elegoo PLA+ @EN2 Series`: 210 °C, 60 °C bed, 5 mm retraction at 60 mm/s, Elegoo start G-code).
Overrides on top: 20 % gyroid infill, no supports, no brim, 0.15 mm elephant-foot compensation.
The flattened files are in `orca-profiles/` and can be imported in OrcaSlicer (File > Import > Import Configs).

Notes
- The tub's R5 back edge has about 1.5 mm of steep overhang at the bed. It prints without
  supports; the first few layers of that edge may be slightly rough.
- Press M2 heat-set inserts into the 4 frame screw bosses and 4 joystick bosses after printing. Screws: 4x M2x14 (cover), 4x M2x5 (joystick).
- Check the values marked `MEASURE` in `cad/concept_c.py` against your parts before printing.

## Fit-check stencil (print this first)

`InkHandheld_fit_stencil_Neptune2_PLA+.gcode`: single-line walls 1 mm tall, no plate. About 13 minutes, 1.4 g.
Leave it on the bed and set the parts straight down inside the outlines.

- **Top outline (cover layout)**: set the display FACE UP so its 4 corner holes drop over the pins.
  The board should sit inside the rectangle. The short tick marks outside the board (top, bottom
  and right) show where the window edges fall: the screen's active area should line up with them.
- **Bottom outline (tub layout)**: battery inside its rectangle; XIAO camera-down inside its
  rectangle with the USB-C end against the top line and the lens over the small circle; joystick
  board over its 4 pins. The big circles are screw and display posts, so nothing should cover them.
- **Small tower**: a real insert boss. Press an M2 insert in to check the hole size.

## Joystick knob (thumb cap)

Source: `cad/knob.py` (STEP/STL in `cad/out/knob*.step|stl`, renders `knob_preview.png`,
`knob_on_frame.png`, `knob_clearance.png`). Process profile: `orca-profiles/process_knob.json`
(0.12 mm layers, 0.2 mm first layer, 4 walls, 100 % infill, outer brim 4 mm, no supports; machine and
filament profiles as above: 210 °C / 60 °C bed).

| File | What | Time | Filament |
|---|---|---|---|
| `InkHandheld_knob_fit_set_Neptune2_PLA+_0.12mm.gcode` | **Print this first**: tight / standard / loose knob + socket gauge bar | ~58 min | 4.2 g |
| `InkHandheld_knob_Neptune2_PLA+_0.12mm.gcode` | One standard knob | ~13 min | 1.0 g |

The `.3mf` files (`InkHandheld_knob.3mf`, `InkHandheld_knob_fit_set.3mf`) hold the same plates and settings.

**Shape.** 16 mm disc with a shallow dish (0.7 mm), two raised rings in the dish and a 24-flute edge for grip,
on a 48° cone that reaches into the frame hole. The stick is a flat metal blade; like the Xbox cap, the knob
grips it in a blind rectangular socket (corner reliefs, lead-in chamfer). The knob sits on the blade tip:
rim 8.4 mm, dish centre 7.7 mm above the frame. It cannot be lower than the blade, whose tip stands about
6.7 mm proud of the frame (from the photos). A lower knob needs a shorter blade.

**Orientation.** As used: dish up, socket opening on the bed. The socket's walls print as accurate XY
holes, the dish and rings come out as fine 0.12 mm contour steps (extra grip), and the 48° underside cone
needs no support. The bed contact is only the 5.6 mm cone tip, so keep the brim. Peel it off afterwards.

**Fit.** Socket = blade + clearance in each direction (nominal blade 1.25 x 0.95 mm):
tight +0.05, standard +0.15, loose +0.25 mm. Dimples on the underside cone mark them: 1 tight, 2 standard, 3 loose.
The gauge bar has six sockets: +-0.05, +0.05, +0.15, +0.25, +0.40, +0.60 mm, with 1 to 6 notches on its top edge.
1. Push the blade into the gauge sockets (stick held still) and find the snug one.
2. Press the matching knob straight down until it seats on the blade tip. Don't twist it, and don't lever it sideways.
   Too tight to seat: use the next looser one. Wobbles or pulls off: the next tighter one, or a drop of glue.
3. If the snug gauge socket is +0.40 or +0.60, the blade is bigger than estimated. Set `BLADE_W`/`BLADE_T` in
   `knob.py`, re-run it, and re-slice with `process_knob.json`.

**Clearance (stick centred in the hole, as concept_c.py places it).** Swing pivot assumed 3 mm under the module
plate, 25° max tilt, 0.6 mm push travel. Minimum gap to the frame and the module plate: 4.3 mm at rest,
3.7 mm pressed, 1.5 mm at 25° tilt and 1.0 mm at 25° tilt + pressed. It keeps >= 0.5 mm up to 27° + press.
The section plot is `cad/out/knob_clearance.png`.

**Check before printing** (values marked `MEASURE` in `knob.py`; re-run it after changing them; it prints the table):
- Blade cross-section (1.25 x 0.95 mm, from photos) and blade-tip height above the frame (6.7 mm). The knob
  keeps >= 0.5 mm only if the tip is no more than 0.6 mm lower than that.
- With the joystick screwed down, the blade must be centred in the 18 mm frame hole within about 1.3 mm.
  In the photos the loose module sits about 3 mm off centre. If it stays there when screwed down, the frame's
  hole needs moving (`JOY_X`) or enlarging.
- Max tilt (25° assumed) and push travel (0.6 mm assumed).
