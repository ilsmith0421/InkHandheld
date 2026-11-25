# Concept C print files (Elegoo Neptune 2, 0.4 mm nozzle, Elegoo PLA+ black)

| Part | File | Orientation | Layer | Time | Filament |
|---|---|---|---|---|---|
| Back tub | `InkHandheld_tub_Neptune2_PLA+_0.20mm.gcode` | Flat back on the bed | 0.20 mm | ~2 h 55 min | 34.5 g |
| Front frame | `InkHandheld_frame_Neptune2_PLA+_0.16mm.gcode` | Face down on the bed, bosses up | 0.16 mm | ~1 h 30 min | 13.0 g |

Copy a `.gcode` to the SD card and print it. The `.3mf` files open in OrcaSlicer with the same
settings for tweaking. The `*_face-down` / `*_back-down` STLs are already oriented for printing.

Settings: 215 °C nozzle (220 °C first layer), 60 °C bed (65 °C first layer), 3 walls,
5 top / 4 bottom layers, 20 % gyroid, outer walls 40 mm/s, 500 mm/s² acceleration,
5 mm retraction at 45 mm/s, 0.2 mm Z-hop, fan 100 % from layer 2, no supports, no brim,
0.15 mm elephant-foot compensation. Profiles are in `orca-profiles/`.

Notes
- The tub's R5 back edge has about 1.5 mm of steep overhang at the bed. It prints without
  supports; the first few layers of that edge may be slightly rough.
- Press M2 heat-set inserts into the 4 frame screw bosses and 4 joystick bosses after printing.
- Check the values marked `MEASURE` in `cad/concept_c.py` against your parts before printing.
