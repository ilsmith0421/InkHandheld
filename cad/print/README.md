# Concept C print files (Elegoo Neptune 2, 0.4 mm nozzle, Elegoo PLA+ black)

| Part | File | Orientation | Layer | Time | Filament |
|---|---|---|---|---|---|
| Back tub | `InkHandheld_tub_Neptune2_PLA+_0.20mm.gcode` | Flat back on the bed | 0.20 mm | ~2 h 56 min | 34.7 g |
| Front frame | `InkHandheld_frame_Neptune2_PLA+_0.16mm.gcode` | Face down on the bed, bosses up | 0.16 mm | ~1 h 26 min | 13.0 g |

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
- Press M2 heat-set inserts into the 4 frame screw bosses and 4 joystick bosses after printing.
- Check the values marked `MEASURE` in `cad/concept_c.py` against your parts before printing.

## Fit-check stencil (print this first)

`InkHandheld_fit_stencil_Neptune2_PLA+.gcode`: two open-frame 0.4 mm plates with 1-line ridges, about 42 minutes, 5 g.

- **Cover stencil** (window + round hole cut through): flip it onto the display. The 4 pins
  should drop into the display holes, the ridge should hug the board edge, and the active
  area should sit centred in the window.
- **Tub stencil** (small lens hole): lay the battery, XIAO (camera down, USB-C against the
  top line, lens over the hole) and the joystick board (pins in its holes) inside their
  outlines. The small tower is a real insert boss: press an M2 insert into it to check the fit.
