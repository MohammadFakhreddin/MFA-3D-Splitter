# MFA 3D Splitter

**Turn a color-painted 3D model into solid single-color pieces you can print separately and put back together.**

![A painted model is split into solid color pieces, which are then pulled apart](docs/images/split-demo.gif)

You paint a model in Bambu Studio or OrcaSlicer, or download one already painted. MFA 3D Splitter cuts it into
watertight parts, one solid part per color region, and lays them out in a single 3MF project with a build plate per
color. Each plate prints in a single filament, with no color changes.

## Why split by color?

Printing a painted model in one go on a single-nozzle multi-material printer (an AMS, an MMU, a filament changer) means
a filament change, and a purge, every time a layer switches color:

- **Waste:** a model with many small color details can purge more filament than the model itself uses.
- **Time:** hundreds of color changes can add hours to a print.
- **Hardware:** you need a multi-material unit at all.

Printing the colors as separate pieces avoids all three. Every piece prints in one filament with no swaps, on any
printer, and you glue or press the pieces together afterwards.

Doing that split by hand is tedious: paint only exists on the surface, so you have to decide where each color goes
*inside* the model, then cut it into closed solids that still fit together. This tool does that for you:

1. **Reads the colors** from Bambu Studio / OrcaSlicer paint (the painted triangles in the project file) or from
   standard 3MF colors and materials, and merges colors that are visually the same.
2. **Cleans up the paint:** refines the borders between colors and folds specks, slivers and thin regions too small to
   print into their neighbors.
3. **Fills the inside:** builds a voxel volume so each point inside the model gets the color of the nearest painted
   surface, with smoothed walls between colors.
4. **Cuts exact solids** with [Manifold](https://github.com/elalish/manifold) mesh booleans, so every piece is
   watertight and the pieces add up to the original volume.
5. **Lays the pieces out on plates:** the pieces of each color are packed onto their own plates (more than one if
   they don't fit the bed), optionally each resting on its largest flat face so it prints without supports.
6. **Writes one 3MF project** in the Bambu / Orca layout, with the plates named after their colors and each part
   tagged with its filament color and extruder. It opens in Bambu Studio, OrcaSlicer and Flashforge's Orca-based
   slicer. You can also ask for the pieces in their assembled positions instead.

| Painted model | Split into pieces | One piece on its own | One plate per color |
|---|---|---|---|
| ![Painted model](docs/images/painted.png) | ![Exploded split](docs/images/exploded.png) | ![Isolated piece](docs/images/isolated.png) | ![Plates](docs/images/plates.png) |

## Two tools

- **`Mfa3dSplitter`**, a command-line tool: one command turns a painted 3MF into a split 3MF. It runs on any platform
  with a C++20 compiler and needs no GPU.
- **`MfaGui`**, a mesh inspector (Windows and Linux, Vulkan): open a model, see its colors, run the split with live progress, and
  look at the result on its plates, or assembled one piece at a time with an exploded view, isolate and hide. See
  [executables/gui/README.md](executables/gui/README.md).

## Install

There are no prebuilt binaries yet; build from source. You need:

- [CMake](https://cmake.org/) 3.20 or newer, and [Ninja](https://ninja-build.org/) (or another CMake generator)
- A C17 / C++20 compiler. Tested with MinGW-w64 GCC 13 on Windows 11 and GCC 13 on Linux. MSVC and macOS should work
  but are not tested yet.
- Git: the first CMake configure fetches the dependencies (git submodules) for you.
- For the gui only: the [Vulkan SDK](https://vulkan.lunarg.com/) (the gui compiles its shaders with `glslc` at
  runtime). A copy to install elsewhere needs no SDK: put `assets` next to the program and leave out the shader
  sources, keeping the `.spv` files.

### Command-line tool only

The fastest build, with the fewest dependencies (lib3mf, expat, Manifold):

```sh
git clone https://github.com/MohammadFakhreddin/MFA-3D-Splitter.git
cd MFA-3D-Splitter
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DMFA_BUILD_GUI=OFF
cmake --build build
```

### Everything (command-line tool and gui)

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
build/executables/gui/MfaGui.exe            # run from the repository root, so it finds assets/
```

Use a Release build for real models: the split is far slower in Debug.

With MinGW, add `-DCMAKE_EXE_LINKER_FLAGS=-static` to get a `Mfa3dSplitter.exe` that runs on other PCs without extra DLLs.

## Usage

```sh
build/executables/cli/Mfa3dSplitter --split my_painted_model.3mf
```

That writes `build/split/my_painted_model_split.3mf`. Open it in your slicer, check each plate's filament and print.
The 2-million-triangle model in the pictures above splits into 11 pieces on 4 plates in under a minute (Release build,
resolution 256).
Common options:

| Option | What it does |
|---|---|
| `--output <dir>` | Where to write the split 3MF |
| `--resolution 16-512` | Voxels along the model's longest side (default 256). Higher keeps finer color details and takes longer |
| `--layout plates\|assembled` | The pieces of each color on their own plates (default), or in their assembled positions |
| `--lay-flat` | Rest each piece on its largest flat face, for printing without supports |
| `--max-colors 1-16` | Merge the least-used colors into their nearest until at most this many remain |
| `--max-plates 1-36` | The most plates to use (36 is the slicers' limit). If more are needed, the output is assembled instead |
| `--min-thickness <mm>` | Color regions thinner than this join a neighbor (default 1, 0 = off) |
| `--wall-smoothing <voxels>` | How much to smooth the walls between colors (default 1.5, 0 = off) |
| `--no-refine` | Skip the border refinement step (faster) |
| `--clearance <mm>` | Gap between the assembled parts (default 0 = off) |
| `--pegs` | Add square pegs and matching pockets between the parts |
| `--check-assembly` | Only warn about parts that cannot be pushed together |

Run `Mfa3dSplitter` with no valid arguments to print the full list. `Mfa3dSplitter --meshes model.3mf` lists the
meshes in a 3MF, with their triangle counts and the model's size, without splitting it.

### Clearance and pegs

Without the options below, the pieces fit together with no gap and have plain walls. To get pieces that plug together:

```sh
build/executables/cli/Mfa3dSplitter --split my_painted_model.3mf --clearance 0.2 --pegs
```

- **`--clearance`** is the full gap between two facing walls; each piece gives half of it. Pegs get the same gap in
  their pockets, on every side and at the tip. 0.15 to 0.2 mm is a good start. The model's outer surface does not move.
- **`--pegs`** puts up to two pegs on each wall between two pieces (`--pegs-per-wall`), 4 x 4 mm and 4 mm long
  (`--peg-size`, `--peg-length`). Where that does not fit, 3/4 and 1/2 of the size are tried, down to 2 mm. At least
  `--pocket-wall` (1.2 mm) of material stays around every pocket.
- The summary lists an order to put the pieces together in, with the direction each one is pushed in. All pegs of a
  piece point along that direction.

You get a warning when no peg fits on a wall, when a peg had to be made smaller, when the clearance breaks a thin piece
apart, and when a piece cannot be pushed in at all, for example a band that runs around the model. The check moves one
piece at a time in a straight line, and it ignores anything that catches by less than the clearance plus 3/4 of a voxel.

## Use it as a library

The split is a static library, `MfaSplit`, so you can add this repository to your own CMake project, for example as a
git submodule:

```sh
git submodule add https://github.com/MohammadFakhreddin/MFA-3D-Splitter.git external/MFA-3D-Splitter
```

```cmake
add_subdirectory(external/MFA-3D-Splitter)
target_link_libraries(my_app PRIVATE MfaSplit)
```

```cpp
#include "split/Split.hpp"

mfa::split::SplitOptions options;
options.input = "painted.3mf";
options.output = "painted_split.3mf";
options.log = [](const std::string &message) { std::puts(message.c_str()); };
mfa::split::SplitResult result = mfa::split::RunSplit(options);
```

Added this way, only the library and its three dependencies are built: the command-line tool and the gui (with Vulkan
and SDL2) are off, and their submodules are not fetched. CMake options:

| Option | Default | |
|---|---|---|
| `MFA_BUILD_CLI` | `ON` on its own, `OFF` as a subproject | Build `Mfa3dSplitter` |
| `MFA_BUILD_GUI` | `ON` on its own, `OFF` as a subproject | Build `MfaGui` and its Vulkan / SDL2 / engine dependencies |
| `MFA_BUILD_TESTS` | `OFF` | Build the tests; run them with `ctest --test-dir build` |
| `MFA_UPDATE_SUBMODULES` | `ON` | Fetch missing submodules during configure. Turn off to manage them yourself |

## Limits

- By default the pieces are plain solids that you glue or press-fit together. Pegs and clearance are optional.
- Color detail is limited by the voxel resolution. Features thinner than about one voxel (or `--min-thickness`) merge
  into a neighboring color.

## Project layout

| Folder | |
|---|---|
| `executables/cli/split/` | The split pipeline (`MfaSplit`): reading, repair, refinement, volume, cutting, clearance and pegs, plate layout, 3MF writing |
| `executables/cli/` | The command-line tool, and the Bambu paint reader (`bambu_paint.c`) |
| `executables/gui/` | The mesh inspector |
| `engine/`, `shared/`, `webview/`, `bedrock/` | The renderer and HTML/CSS interface the gui is built on, from MFA Engine |
| `submodules/` | lib3mf, expat, Manifold, SDL2, Vulkan headers and loader (fetched by CMake) |

## License

[MIT](LICENSE). Third-party code keeps its own license: lib3mf (BSD-2-Clause), expat (MIT), Manifold (Apache-2.0),
SDL2 (zlib), Vulkan-Headers and Vulkan-Loader (Apache-2.0), litehtml (BSD-3-Clause), glm (MIT), Dear ImGui and ImPlot
(MIT), stb (public domain / MIT), nlohmann/json (MIT), tinygltf and tinyobjloader (MIT), and the Public Sans and
JetBrains Mono fonts (SIL OFL 1.1).
