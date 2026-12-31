# MFA 3D Splitter CLI

Run `Mfa3dSplitter` from the repository root to slice the default painted 3MF, or to see the help when that file is not there. Passing a Bambu project as the sole argument also runs the slicer. Use the following form to choose options explicitly.

```powershell
.\build\executables\cli\Mfa3dSplitter.exe --color-slices 'C:\path\to\model.3mf' --resolution 160 --paint-depth 2 --output build/color-slices
```

The C implementation in `bambu_paint.c` and `color_slices.c` uses lib3mf's C bindings for the mesh and its placement, bundled libzip for the archive, and Expat for Bambu's triangle paint XML. Paint subdivisions are sampled as filament slots. The nearest sampled surface determines the material within the chosen depth, in millimeters, and the base filament fills the core.

- `slices.svg` shows six horizontal slices and two vertical sections in the 3MF's filament colors.
- `volume.nrrd` stores every voxel as an unsigned byte, with X changing fastest. Zero is empty space. The header stores the grid transform, the base filament, and the palette.

This preview expects one closed, placed Bambu-style mesh and uses a dense grid. Voxel resolution limits fine details. The output is a material label volume for inspection and carries no printer toolpaths.
