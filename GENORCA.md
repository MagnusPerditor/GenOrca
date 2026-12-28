# GenOrca

JP's personal build of [OrcaSlicer](https://github.com/OrcaSlicer/OrcaSlicer) (AGPL-3.0, like Orca),
kept as a small set of changes on top of an Orca release tag. Current base: **Orca v2.5.4**.

## What is different from Orca

- **Runs beside regular Orca.** Its own data folder (`%APPDATA%\GenOrca`), install folder, Start
  menu entry and uninstall entry, so the two never share settings. Sliced G-code still says
  OrcaSlicer in its header, so Klipper/Moonraker read the thumbnails and print time as usual.
- **3D Maker Generators built in.** `resources/genorca/plugins/maker_generators.py` is installed and
  turned on at start, and again whenever its version changes (removing it keeps it removed until the
  next version).
- **JP's presets built in.** `resources/genorca/profiles/{machine,filament,process}` are copied into
  `user/default` once per preset set (`PROFILE_SET` in `src/slic3r/GUI/GenOrcaSeed.cpp`), only where a
  preset of that name is missing, so changes made in the app are kept. Pick the Qidi Q1 Pro,
  Snapmaker U1 and Flashforge Adventurer 3 in the first-run wizard so the presets they build on are there.
- **Snapmaker U1 print options.** For a U1 printer preset that sends through Moonraker, *Upload and Print* shows
  which toolhead prints each filament (matched to what is loaded, by material and colour) and Auto leveling,
  Flow calibration and Time-lapse. They go to the printer as Snapmaker's slicer sends them
  (`SET_PRINT_EXTRUDER_MAP`, `SET_PRINT_USED_EXTRUDERS`, `SET_PRINT_PREFERENCES`) just before the upload.
  Code: `src/slic3r/GUI/GenOrcaU1SendDialog.cpp`, hooked in `Plater::send_gcode_legacy`.
- **Printer connections from Orca.** On the first start, the printers regular OrcaSlicer is connected to
  (its `local_machines` in `%APPDATA%\OrcaSlicer\OrcaSlicer.conf`: address, name, printer agent, access code,
  and the last selected printer) are copied into GenOrca, so the Device tab and sending work right away.
  Printers GenOrca already has are left alone; this happens once (`connections` in `genorca_seed.json`).
- **Color by region.** Right-click an object (or a part) > Color by region... finds regions from the model's
  shape: flat tops at each height (a raised bow, a letter), sloped or curved tops, separate bodies, and optional
  height bands. Each region gets a filament and becomes its own part, cut straight down through the model or only
  to a set depth below its top, so the colour goes all the way through instead of the thin skin painting gives.
  Optionally, Claude suggests the filaments from a description in words (Anthropic API key, kept in GenOrca's
  settings; it gets a top-view picture of the numbered regions and their sizes and heights). Without a key,
  Copy for Claude / Copy picture put the same question on the clipboard for a Claude chat, and Paste answer reads
  the reply back.
  Code: `src/slic3r/GUI/GenOrcaRegions.cpp` (regions and cutting) and `GenOrcaColorByRegion.cpp` (dialog, Claude).
- **Window title** says GenOrca.

All of the code is in `src/slic3r/GUI/GenOrcaSeed.cpp` and `GenOrcaU1SendDialog.cpp`, a few lines in `GUI_App.cpp`, `Plater.cpp`,
`libslic3r/utils.cpp`, the CPack block in `CMakeLists.txt`, `version.inc`, and the workflow below.

## Building

Actions > **GenOrca Windows build** > Run workflow. Download the installer or portable folder from
the finished run's artifacts.

## Moving to a new Orca release

```
git fetch upstream --tags
git rebase --onto vX.Y.Z v2.5.4 genorca   # replay the GenOrca commits on the new tag
```
Fix any conflicts (usually only the CPack block or the title lines), update the base version above,
push, and run the build.

## Updating the bundled generators or presets

Copy the new `maker_generators_orca_plugin.py` from the 3DMakerGenerators build to
`resources/genorca/plugins/maker_generators.py`. For presets, replace the files under
`resources/genorca/profiles` and bump `PROFILE_SET`.
