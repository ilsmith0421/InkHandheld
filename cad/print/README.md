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
