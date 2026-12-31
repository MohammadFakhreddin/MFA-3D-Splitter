# Mesh Inspector (MfaGui)

This app shows a mesh in a 3D view with simple Blinn-Phong specular lighting. The whole interface is HTML/CSS drawn by the engine webview (litehtml rendered with Vulkan). It has no ImGui UI.

It reads 3MF, glTF and GLB files. It can also run the color split, which is the same code as `Mfa3dSplitter --split` (the `MfaSplit` library in `executables/cli`). You can then inspect the resulting parts one at a time.

## Build and run

```
cmake -S . -B build -G Ninja
cmake --build build --target MfaGui
build/executables/gui/MfaGui.exe [mesh.3mf] [--script commands.txt]
```

`MFA_BUILD_GUI` (default `ON`) turns the target off in the root CMake file.

## Controls

- **Open...** opens a file dialog (on Linux with zenity). You can also drag a `.3mf`, `.gltf` or `.glb` file onto the window.
- Drag with the left mouse button over the 3D view to orbit. Use the wheel to zoom. Input over the side panels goes to the UI.
- **Reset view** puts the camera back in the default framing.
- `F5` reloads `assets/ui/gui/index.html` and `gui.css` from disk. `F12` saves a screenshot to the working folder.
- Part keys:
  - Left / right arrow: previous / next part
  - `I`: isolate the selected part
  - `H`: hide the selected part
  - `Esc`: clear the selection
  - `P`: switch between the plates and assembled views (after a split)

## Color split (left panel)

1. Open a colored 3MF: standard 3MF colors, or a Bambu Studio / Orca Slicer painted project.
2. Set the split options. They are the cli's options, with the cli's defaults:
   - **Resolution:** voxels along the longest side, 64-512; default 256.
   - **Smoothing:** wall smoothing in voxels; 0 turns it off.
   - **Refine:** refine the color boundaries with random walks.
   - **Lay flat:** rest every part on its largest flat face on its plate (`--lay-flat`). Turning it on or off after a split lays the shown split out again in a few seconds and rewrites its 3MF, without splitting again.
   - **Clearance:** gap between the assembled parts, in mm (`--clearance`); default off.
   - **Pegs:** square pegs and matching pockets between the parts (`--pegs`). Turning it on sets a clearance of 0.2 mm if
     there is none yet. What does not fit is listed over the 3D view after the split.
3. Click **Split by color**. The split runs on a background thread, and the status line shows the current stage and the elapsed time. You can't open another file until it finishes.

   It takes about a minute for the 2M-triangle sample. A Debug build is slower, because only Manifold is optimized there.
4. When it finishes, the split 3MF is loaded and shown on its plates, in the filament colors. It holds one colored object per piece. Each color has its own plate (or plates), as the slicer shows them: the plate grid, the bed size from the source project's printer (else 256 x 256 mm), parts packed in rows and centered.

   The panel shows the number of colors, parts and plates, and the split time. Then:
   - **Save split as...** copies the result where you choose. Until then it sits in `%TEMP%/MfaGui/<name>_split.3mf`.
   - **Show original** reopens the source file.

## Inspecting parts (right panel)

- **View: Plates / Assembled** (after a split, or `P`): the parts on their plates, as the 3MF prints them, or where they sit in the model. The plates are tinted with the color printed on them.
- **Explode -/+** (assembled view) pulls the parts away from the model center, from 0% to 200%. The view refits so everything stays on screen.
- Click a part row to select it. The other parts are dimmed. Click the row again to clear the selection.
- The box at the start of a row hides or shows that part. **Show all** brings every part back.
- **Selected part** shows the selected part's details:
  - Name, color, triangle count.
  - Enclosed volume, in mm³ for 3MF.
  - Bounding-box size.
- Selected-part buttons:
  - **Prev / Next** step through all parts, including those past the 16 listed rows.
  - **Isolate** shows the selected part alone, centered and filling the view, so the walls cut between colors are visible.

How a file is divided into parts and colored:

- **Bambu Studio / Orca Slicer painted project:** one part per paint color. The colors are read by the split's own reader (`mfa::split::LoadLabeledMesh`, merged the same way), so they are exactly what the split will use. A color region is an open piece of the surface, so its volume shows as "-". The model's total volume is still exact.
- **Standard 3MF:** one part per object, colored by its triangle colors or its object-level color or base material. An object whose triangles have several colors becomes one part per color. The split's output is one colored object per piece, so each piece is a part.
- **Objects without colors:** they get a palette color.
- **glTF:** shown as one part.

The File section shows the number of colors and where they came from. Files load on a background thread, so the window stays responsive while a large or painted file is read.

## Test scripts

`--script` runs one command per frame through the same code paths as the mouse and keyboard. This lets you check the app without a visible desktop.

| Command | What it does |
|---|---|
| `click <element id>` | Moves the mouse to the element's center and clicks it, so it goes through the webview hit test and click listeners |
| `key <right\|left\|i\|h\|p\|esc\|f5>` | Presses that key |
| `open <path>` | Opens a file |
| `wait <frames>` | Waits that many frames |
| `waitsplit` | Waits until a running split finishes |
| `shot <png>` | Saves a screenshot |
| `dump` | Logs the state: selection, isolate, explode, visibility, split settings (with lay flat), view, plate count and status |
| `quit` | Closes the app |

Lines that start with `#` are skipped. For example:

```
wait 10
click btn-split
waitsplit
click part-2
click btn-isolate
shot isolated.png
dump
quit
```

## Requirements and assets

You need:
- A graphics driver with Vulkan support.
- To run from the source tree, the Vulkan SDK including `glslc`: shaders are compiled at runtime. A copy without the
  shader sources uses the `.spv` files and needs no SDK.
- The shaders under `assets/shaders/`.
- The PublicSans and JetBrains Mono fonts under `assets/fonts/`.
- The UI under `assets/ui/gui/`.

The UI font atlas covers ASCII only, so keep the HTML text ASCII.

## Expected result

A dark window opens with the file, geometry and split panel on the left, the parts panel on the right, and the 3D view between them. Opening the sample `assets/20261124211332_8c948214.3mf` and clicking **Split by color** gives these results:
- At resolution 256: 11 parts in 4 colors, on 4 plates (one per color: red, white, green, skin).
- At resolution 128: 10 parts.
- Either way, the total volume matches the original, 74,465.7 mm³.
