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

## Joystick knobs (thumb caps)

Source: `cad/knob.py` (`python knob.py` writes both sizes; STEP/STL in `cad/out/knob*.step|stl`, renders
`knob*_preview.png`, `knob*_on_frame.png`, `knob*_clearance.png`). Process profile: `orca-profiles/process_knob.json`
(0.12 mm layers, 0.2 mm first layer, 4 walls, 100 % infill, outer-only brim 4 mm, no supports, aligned seam,
slow outer and small perimeters; machine and filament profiles as above: 210 °C / 60 °C bed).

### Current pick: tall knob with crush ribs (second fit set)

Ian's first print: he prefers the tall knob, but every plain socket came out a little loose. Even the gauge's
-0.05 socket (1.94 x 1.25 mm) was closest but not snug, so this printer prints the socket oversize. The second
set keeps the tall knob's shape, sizes the socket to that closest gauge socket (**1.94 x 1.25 mm**, blade -0.05),
and adds **two crush ribs on each long wall**. Those are 0.6 mm wide vertical half-rounds that press on the
blade's broad faces.

| Knob | Socket | Ribs proud | Gap at the ribs (blade 1.30) | Mark: radial grooves under the cone |
|---|---|---|---|---|
| `knob_rib1` | 1.94 x 1.25 mm | 0.10 mm | 1.05 mm | 1 |
| `knob_rib2` | 1.94 x 1.25 mm | 0.15 mm | 0.95 mm | 2 |
| `knob_rib3` | 1.94 x 1.25 mm | 0.20 mm | 0.85 mm | 3 |

The grooves (not dimples) tell these apart from the first-set knobs.

| File | What | Time | Filament |
|---|---|---|---|
| `InkHandheld_knob_rib_fit_set_Neptune2_PLA+_0.12mm.gcode` | rib1 + rib2 + rib3 + rib gauge | ~60 min | 4.2 g |
| `InkHandheld_knob_rib2_Neptune2_PLA+_0.12mm.gcode` | one rib2 knob | ~14 min | 1.0 g |

Each has a matching `.3mf`.

**Why ribs instead of just a smaller rectangle.** The printer's offset isn't known exactly; the plain sockets
showed it is at least +0.05 mm. With flat walls, an interference that is slightly too large jams the blade
before it seats. One slightly too small and the knob wobbles. The ribs hold the interference on four narrow
contacts: the blade shaves or squashes them, so a firm grip covers a much wider band of printer error. The flat
walls just guide the blade. They don't need to be printed fine enough to matter, either: in the sliced G-code
the ribs come out at full size. The gap at the ribs is 1.05 / 0.95 / 0.85 mm against 1.25 mm between them, from
the third layer up. Below that, the 0.35 mm lead-in stays rib-free.

**Rib gauge** (`knob_rib_gauge`, 1 to 6 notches): six sockets of 1.94 x 1.25 mm with ribs 0, 0.05, 0.10, 0.15,
0.20 and 0.25 mm proud. That is a gap at the ribs of 1.25 down to 0.75 mm, i.e. blade -0.05 to -0.55 across the
thickness. Sockets 3, 4 and 5 match knobs rib1, rib2 and rib3. The rib-free socket 1 is the old -0.05 size, for
reference. Push the blade in (stick held still) and pick the knob that matches the firmest socket the blade still
goes into fully.

**Fitting.** Hold the stick from the side so the push doesn't load the switch and gimbal. Press the knob straight
down until it seats on the blade tip (about 5.4 mm of grip). Don't twist it. If it won't go fully down, use the
next lower rib number.

### Both sizes (first fit set)

Two sizes. Pick the one that matches your blade (on Ian's printer the plain sockets below printed loose; see above):

| Knob | For | Disc | Top above the frame | Tell-tale |
|---|---|---|---|---|
| **Tall** `knob*` | untrimmed blade (tip ~6.7 mm above the frame) | 16 mm | rim 8.4 mm, dish centre 7.7 mm | plain rim |
| **Low** `knob_low*` | blade trimmed to 3.1 mm above the frame | 11.2 mm | rim 4.5 mm, dish centre 4.0 mm | V notch across the rim |

| File | What | Time | Filament |
|---|---|---|---|
| `InkHandheld_knob_low_fit_set_Neptune2_PLA+_0.12mm.gcode` | Tall standard + low tight / standard / loose + socket gauge | ~45 min | 3.0 g |
| `InkHandheld_knob_fit_set_Neptune2_PLA+_0.12mm.gcode` | Tall tight / standard / loose + socket gauge | ~57 min | 4.1 g |
| `InkHandheld_knob_Neptune2_PLA+_0.12mm.gcode` | One tall standard knob | ~13 min | 1.0 g |
| `InkHandheld_knob_low_Neptune2_PLA+_0.12mm.gcode` | One low standard knob | ~6 min | 0.35 g |

Each `.gcode` has a matching `.3mf` (`InkHandheld_knob*.3mf`) with the same plate and settings.

**Shape.** A dished disc with two raised rings in the dish and a fluted edge for grip, on a cone that reaches into
the frame hole (48° for the tall knob, 45° for the low one). The stick is a flat metal blade. Like the Xbox cap,
the knob grips it in a blind rectangular socket with corner reliefs and a lead-in chamfer. The knob sits on the
blade tip, so the blade sets its height. The low knob's disc is smaller because it sits down in the hole: a wider
disc would hit the chamfer at full tilt, or need a flatter underside that can't print without supports.

**Orientation.** Print as used: dish up, socket opening on the bed. The socket walls print as accurate XY holes,
the dish and rings come out as fine 0.12 mm steps (extra grip), and the underside cone needs no support. The bed
contact is only the cone tip (5.6 mm tall knob, 4.6 mm low knob), so keep the brim. Peel it off afterwards.

**Fit.** The blade measures **1.99 x 1.30 mm** (Ian, calipers, 2026-11-29). Socket = blade + clearance in each
direction; the same for both sizes:

| Variant | Socket | Mark (dimples under the cone) |
|---|---|---|
| tight | 2.04 x 1.35 mm | 1 |
| standard | 2.14 x 1.45 mm | 2 |
| loose | 2.24 x 1.55 mm | 3 |

The gauge bar has six sockets with 1 to 6 notches on its top edge: -0.05, +0.05, +0.10, +0.15, +0.25 and
+0.40 mm, which is 1.94 x 1.25 up to 2.39 x 1.70 mm.
1. Push the blade into the gauge sockets (stick held still) and find the snug one.
2. Press the matching knob straight down until it seats on the blade tip. Don't twist it, and don't lever it sideways.
   Too tight to seat: use the next looser one. Wobbles or pulls off: the next tighter one, or a drop of glue.
3. If the snug gauge socket is outside the knob variants (+0.05 to +0.25), set `SOCKET_CLR`/`VARIANTS` in
   `knob.py` to it, re-run, and re-slice with `process_knob.json`.

**Print accuracy at the socket.**
- *Undersize small holes:* Orca's hole XY compensation is left at 0, so the toolpaths follow the model.
  FDM holes usually come out about 0.1 to 0.15 mm small, and the variants bracket that. Standard (+0.15) is meant
  to come out snug; the gauge shows which way your printer goes.
- *Elephant's foot:* the socket opens on the bed. A 0.35 mm x 45° lead-in chamfer at the mouth plus Orca's
  0.15 mm first-layer compensation keep it open. In the sliced G-code the opening is 2.84 x 2.22 mm on the
  first layer (standard knob), 2.31 x 1.62 on the second, and exactly 2.14 x 1.45 from the third layer up.
- *Brim:* outer-only, so it can't reach into the socket. The G-code shows no extrusion inside the opening.
- *Socket end:* the blade seats at the designed depth. Above that, a 0.3 mm x 45° chamfered roof leaves only a
  0.8 mm wide flat bridge, so there is no sagging ceiling to stop the blade. The roof zone is the 0.3 mm extra
  depth. A seat that is free to slide would leave the knob's height, and so its clearance, undefined.
- *Corners:* round reliefs in the four corners clear the blade's sharp edges. The seam is "aligned" (sharp
  corners, kept off the flats). Outer and small perimeters run slow.

**Trimming the blade for the low knob.**
1. Measure the blade tip height above the frame's top face with the joystick screwed in and at rest
   (calipers' depth rod on the frame next to the hole). The model assumes 6.7 mm.
2. Mark the blade at **3.1 mm above the frame top**. With a 6.7 mm tip that means cutting **3.6 mm off the free
   end**. Cut from the tip end only: leave the root and the gimbal alone.
3. Take the joystick out to cut, or shield the module from metal filings (tape over the opening). Cut with flush
   cutters or a fine file or rotary tool, holding the blade so the gimbal takes no force. Square off the end,
   file a tiny chamfer on it, and remove all filings.
4. **Err on the long side.** A tip of 3.1 to 4.0 mm is fine: the knob just rides higher (clearance grows from
   0.63 mm to 1.25 mm at +1 mm). A tip below 3.0 mm drops the knob too far and it can hit the module plate at
   full tilt + press. The low knob grips 2.5 mm of blade (the minimum, as the module plate sets how low the socket
   can start). A shorter grip means a weaker press fit.

**Clearance (stick centred in the hole, as concept_c.py places it).** Swing pivot assumed 3 mm under the module plate,
0.6 mm push travel. Minimum gap to the frame hole and chamfer and the module plate; the section plots are
`cad/out/knob_clearance.png` and `knob_low_clearance.png`:

| Stick | Tall | Low |
|---|---|---|
| at rest | 4.26 mm | 3.90 mm |
| pressed 0.6 mm | 3.66 mm | 3.30 mm |
| 10° tilt + pressed | 2.19 mm | 1.88 mm |
| 20° tilt + pressed | 1.49 mm | 0.98 mm |
| 25° tilt (not pressed) | 1.54 mm | 1.23 mm |
| 25° tilt + pressed | 0.98 mm | 0.63 mm |
| max tilt with press keeping >= 0.5 mm | 27.0° | 26.5° |
| stick off-centre allowed at 25° + press | 1.3 mm | 0.5 mm |

**Check before printing** (values marked `MEASURE` in `knob.py`; re-run it after changing them; it prints the tables):
- Blade-tip height above the frame (6.7 mm untrimmed, from photos;
  `TIP_Z_LOW` 3.1 mm after trimming). The tall knob keeps >= 0.5 mm only if the untrimmed tip is no more than
  0.6 mm lower than assumed.
- With the joystick screwed down, the blade must be centred in the 18 mm frame hole: within 1.3 mm for the tall
  knob, 0.5 mm for the low one. In the photos the loose module sits about 3 mm off centre. If it stays there when
  screwed down, the frame's hole needs moving (`JOY_X`) or enlarging.
- Max tilt (25° assumed) and push travel (0.6 mm assumed).
