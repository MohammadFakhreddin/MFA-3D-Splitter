# MFA 3D Splitter: roadmap and curriculum

A learning project: a general-purpose tool that finds the color regions of a mesh, splits the solid into
printable parts, and puts parts of the same color on the same plate. Step 1 is a CLI; step 2 is a UI on my own
engine. Tick lessons off as they are done.

## Curriculum: every lesson from empty engine to finished product

Each lesson has the same shape: **concepts** (taught in chat, with references), an **exercise** you code, and a
**done when** check you can run. I review your code after each exercise before we move on. Lessons map to the
roadmap milestones (M1–M6) below.

### Part A: Getting the data in (Step 1, M1)
- [ ] 1. **Project structure for an engine + CLI.**
  - Concepts: static library vs executable in CMake, target-based includes/links, submodules, why the engine must
    not print or exit, error handling with exceptions vs result types.
  - Exercise: create `engine/` with an empty `Scene` and a `LoadScene(path)` stub, and link the CLI to it.
  - Done when the CLI builds against the engine on your machine.
- [ ] 2. **3MF anatomy and the build tree.**
  - Concepts: the OPC zip package, `_rels`, model parts, resources vs build items, components, 4×3 transforms and
    composing them, units.
  - Exercise: walk build items → components → meshes with lib3mf and emit world-space triangles in mm.
  - Done when the sample gives 1,952,862 triangles and a 60.6×43.4×84.0 mm bounding box.
- [ ] 3. **Colors in standard 3MF.**
  - Concepts: `pid`/`p1..p3` per corner, object-level properties, color groups, base materials, texture groups,
    multiproperties, the uncolored case. A review of today's `main.cpp` bugs.
  - Exercise: design `TriangleColor` (per-corner RGBA plus source) and fill it.
  - Done when a hand-made test 3MF with each property type reads back correctly.
- [ ] 4. **Slicer paint.**
  - Concepts: why lib3mf can't see `paint_color` / `mmu_segmentation`, a streaming XML pass with Expat over libzip,
    the subdivision-tree encoding (read the decoder in `bambu_paint.c`), palettes from slicer config files.
  - Exercise: port the decoder to C++ yourself and support both attribute names.
  - Done when the sample's per-slot triangle area matches the C prototype.
- [ ] 5. **Cross-platform reliability.**
  - Concepts: UTF-8 vs ANSI `argv` on Windows (`wmain`/`GetCommandLineW`), `std::filesystem::path` and `u8string`,
    non-ASCII names inside archives, asserts that vanish in release, size types, endianness. CI on
    Windows/Linux/macOS with GitHub Actions.
  - Exercise: load the sample from a folder named `測試 ü` and add a CI matrix.
  - Done when CI is green on 3 OSes.
- [ ] 6. **Seeing what you loaded.**
  - Concepts: writing 3MF with lib3mf, object/triangle color properties, round-trip tests.
  - Exercise: write the extracted colored mesh back out and open it in a slicer.
  - Done when the colors look identical to the input in PrusaSlicer/Orca.

### Part B: Meshes you can trust (Step 2, M2)
- [ ] 7. **Mesh topology.**
  - Concepts: indexed meshes, edge maps, half-edges, boundary/non-manifold edges, orientation consistency, Euler
    characteristic, connected components (union-find).
  - Exercise: write `AnalyzeMesh()`.
  - Done when it reports the sample's 3 shells, 6 boundary edges, 4 non-manifold edges and 4 duplicate triangles.
- [ ] 8. **Why cutting meshes is hard.**
  - Concepts: floating-point predicates, degeneracies, why naive plane-cut code breaks, exact/robust approaches,
    how Manifold guarantees manifold output.
  - Exercise: add Manifold as a submodule, cut a cube with a plane, then intersect it with a sphere.
  - Done when volumes match the analytic values and the results are manifold.
- [ ] 9. **Mesh repair.**
  - Concepts: deduplication, debris removal, vertex welding (`MeshGL::Merge`), hole filling, self-intersections and
    union-of-shells.
  - Exercise: write `RepairMesh()` and import the sample into Manifold.
  - Done when `Status()` is NoError and the volume is stable before and after.
- [ ] 10. **Partitioning a solid with cutters.**
  - Concepts: sequential intersect/subtract so parts tile the solid exactly, `Decompose`, sliver handling.
  - Exercise: split a two-color cube and a sphere by a hand-made cutter.
  - Done when part volumes sum to the input within 1e-6 relative.

### Part C: From colors to regions (M3, M5)
- [ ] 11. **Color science for filaments.**
  - Concepts: sRGB vs linear, CIELAB, ΔE2000, area-weighted histograms, k-means and its initialization (k-means++).
  - Exercise: write `BuildPalette()` with `--colors` / `--palette` / `--merge-delta-e`.
  - Done when near-duplicate colors merge on a test mesh.
- [ ] 12. **Discrete differential geometry.**
  - Concepts: vertex normals, the cotangent Laplacian, mean/Gaussian/principal curvature (Meyer et al.), normal
    curvature along an edge, isophotic metric, minima rule (paper §2.1).
  - Exercise: compute curvature and the paper's edge weights (eq. 5–6).
  - Done when a colored curvature preview shows concave creases.
- [ ] 13. **Sparse linear algebra.**
  - Concepts: graph Laplacian, Dirichlet problems, CSR storage, conjugate gradient, Jacobi preconditioning,
    convergence and tolerances.
  - Exercise: write `SparseSolver` and solve a heat-diffusion test.
  - Done when the solution matches a dense solve on small graphs.
- [ ] 14. **Constrained random walks (the paper).**
  - Concepts: random walks as harmonic functions, seeds/soft/hard constraints (eq. 3–4), λ = 3dᵢ, the multi-label
    extension (§6), choosing seeds and the unknown band automatically from colors.
  - Exercise: write `RefineLabels()` with a constraints API.
  - Done when a jagged painted cap on a sphere becomes smooth and snaps to a crease.
- [ ] 15. **Contour optimization (optional, paper §3).**
  - Concepts: contour area G, splitting it for Dijkstra, the energy (eq. 7), hard-constraint chaining.
  - Exercise: implement it and compare against argmax labels.
  - Done when boundaries are smoother by measured turning angle.

### Part D: From surface regions to printable parts (M3, M4)
- [ ] 16. **Voxels and inside/outside.**
  - Concepts: grids, ray parity, multi-axis voting for robustness, memory budgeting.
  - Exercise: port the voxelizer from `color_slices.c`.
  - Done when the inside volume ≈ the Manifold volume within 1 %.
- [ ] 17. **Distance transforms.**
  - Concepts: exact EDT (Felzenszwalb–Huttenlocher, the `distance_line` code), carrying labels, full partition vs
    shell+core.
  - Exercise: write `PartitionVolume()`.
  - Done when the slice SVG matches the prototype.
- [ ] 18. **Label fields → cutter solids.**
  - Concepts: signed fields per label, trilinear sampling, marching cubes/tetrahedra, `Manifold::LevelSet`,
    cleaning labels (majority filter, small components).
  - Exercise: build the cutters and run Lesson 10's partition on the sample.
  - Done when `assembly.3mf` looks right and the volumes sum.
- [ ] 19. **Print orientation.**
  - Concepts: overhangs and support, candidate directions, scoring, rotations as matrices/quaternions.
  - Exercise: write `ChooseOrientation()`.
  - Done when parts sit on their largest cut face and the overhang area drops versus the original pose.
- [ ] 20. **Plate layout.**
  - Concepts: 2D bin packing, MaxRects heuristics, spacing, overflow plates.
  - Exercise: write `LayoutPlates()`.
  - Done when the property test shows no overlaps and everything stays inside the bed.
- [ ] 21. **Output.**
  - Concepts: writing per-color 3MF plates, object names/colors, `manifest.json` design for the future UI.
  - Exercise: finish the CLI.
  - Done when the sample produces per-color files that slice cleanly.

### Part E: Engineering the product (throughout, finishing M4)
- [ ] 22. **Testing strategy.**
  - Concepts: synthetic meshes, golden files, property tests, ctest.
  - Exercise: grow the test suite as each lesson lands.
- [ ] 23. **Performance on big meshes.**
  - Concepts: profiling, memory layout, avoiding per-triangle allocations, parallelism (std::execution / TBB),
    2M-triangle targets.
  - Exercise: profile the sample run.
  - Done when the full pipeline takes under a minute.
- [ ] 24. **CLI design.**
  - Concepts: argument parsing, validation, exit codes, progress output, reproducibility.
  - Exercise: polish the CLI described in the roadmap.

### Part F: Toward the UI (Step 2, M6)
- [ ] 25. **Engine API for interactive use.**
  - Concepts: a stable C++ API boundary, progress and cancellation callbacks, caching stages so only what changed
    is recomputed, threading.
  - Exercise: make `Pipeline` resumable from any stage.
- [ ] 26. **Interactive cutting (paper §4).**
  - Concepts: mapping screen strokes to vertices (picking, front-face visibility), seed/soft/hard modes,
    auto-generated seeds for constraint-only input.
  - Exercise: drive `RefineLabels()` from strokes in your engine.
  - Note: lesson 39's picking (Part G) provides the stroke-to-vertex mapping if you do the rendering track.
- [ ] 27. **Extensions.**
  - Texture colors (texture2d + image decoding), OBJ/PLY vertex-color readers. Alignment pegs and clearance between
    parts are done (`split/Joints.cpp`, `--pegs` and `--clearance`).

### Part G: Rendering (optional, for fun)
These lessons build a vk::raii renderer in this repo (`renderer/` + `executables/viewer`, SDL3, Vulkan 1.3),
porting as much as possible from `C:\Projects\MFA_Engine_V.2.0.0`. They only depend on Part A through the
`Scene` type (lessons 31 and 39), and `ShapeGenerator` works as a fallback.
- [ ] 28. **Renderer architecture and vk::raii.**
  - Concepts:
    - Vulkan-Hpp vs the C API; `vk::raii` ownership chains (Context → Instance → PhysicalDevice → Device);
      destruction order = reverse member order; exceptions vs `vk::Result`; dispatch.
    - Vulkan 1.3 core features we'll use: dynamic rendering, synchronization2, buffer device address, descriptor
      indexing.
    - How V2's `RenderBackend` free functions and `*Group` structs collapse into RAII members. Debug utils messenger
      instead of debug report.
  - Exercise: a `renderer/` library that creates the instance, messenger and device, and logs the GPU.
  - Done when the validation layers report nothing on exit (nothing leaked).
  - Port from: `RenderBackend.cpp` (instance/device/extension queries), `LogicalDevice.cpp`.
- [ ] 29. **SDL3 window, swapchain, frames in flight.**
  - Concepts:
    - `SDL_Vulkan_CreateSurface`, swapchain creation and recreation on resize/minimize, present modes.
    - Frames in flight with fences and semaphores; sync2 image layout transitions; dynamic rendering instead of
      `VkRenderPass`.
  - Exercise: an animated clear color in `executables/viewer`.
  - Done when resize and minimize produce no validation errors.
  - Port from: `SwapChainRenderResource`, `DisplayRenderPass`, `LogicalDevice` frame loop.
- [ ] 30. **Shaders and pipelines.**
  - Concepts: compiling GLSL → SPIR-V at build time with a CMake custom command (replacing V2's runtime `std::system`
    glslc call), pipeline layouts, push constants, dynamic state, pipeline cache, optional hot reload.
  - Exercise: a triangle.
  - Done when editing a shader rebuilds only the SPIR-V.
  - Port from: `ImportShader`, `AssetShader`, `CreateGraphicPipeline`.
- [ ] 31. **Memory, buffers and SSBOs.**
  - Concepts:
    - Memory heaps and types; VMA vs V2's manual allocation; staging uploads.
    - UBO vs SSBO vs push constants; std140 vs std430 alignment; buffer device address; vertex pulling with
      `gl_VertexIndex`.
  - Exercise: upload the gnome from lesson 2's `Scene` (or `ShapeGenerator` if Part A isn't done) plus a per-triangle
    color SSBO.
  - Done when all 2M triangles render flat-colored at interactive frame rates.
  - Port from: `BufferTracker`, `shared/Buffers`, `CreateBuffer*`.
- [ ] 32. **Camera, depth, input and ImGui.**
  - Concepts: SDL3 events, arcball math, depth buffer formats, the ImGui SDL3 and Vulkan backends with dynamic
    rendering.
  - Exercise: orbit the gnome and add a stats/toggles panel and a bed grid.
  - Port from: `camera/*`, `UI.cpp`, `DepthRenderResource`, `GridPipeline`/`GridRenderer`.
- [ ] 33. **Descriptors and glTF import.**
  - Concepts:
    - glTF 2.0 structure (scenes/nodes/meshes/primitives/accessors/bufferViews), node transforms,
      metallic-roughness materials, textures/samplers, mipmap generation.
    - Descriptor layouts and bindless textures (descriptor indexing).
  - Exercise: load Khronos sample assets (DamagedHelmet, Sponza).
  - Done when Sponza renders textured.
  - Port from: `ImportGLTF`, `AssetGLTF_Mesh`/`Model`, `ImportTexture`, `AssetTexture`, `DescriptorSetSchema`.
- [ ] 34. **Physically based shading.**
  - Concepts: radiometry basics, Cook-Torrance with GGX/Smith/Schlick, linear vs sRGB, HDR render target, tone
    mapping and exposure.
  - Exercise: forward PBR with a few point lights.
  - Done when DamagedHelmet looks close to the Khronos glTF Sample Viewer.
  - Port from: `BlinnPhongPipeline` (as the starting point).
- [ ] 35. **Deferred rendering.**
  - Concepts:
    - G-buffer design (albedo+metallic, octahedral normal+roughness, emissive, depth); multiple render targets with
      dynamic rendering; reconstructing position from depth; a full-screen lighting pass.
    - Hundreds of lights in an SSBO, with optional tiled/clustered light culling in compute.
    - Limits: transparency needs a forward pass, and MSAA doesn't fit. Debug views per target.
  - Exercise: Sponza with 1,000 lights.
  - Done when each G-buffer target can be viewed and you have measured frame time against forward rendering.
  - Port from: `SceneRenderPass`/`SceneFrameBuffer`/`SceneRenderResource` (ideas), `MSAA_RenderResource` (for
    comparison).
- [ ] 36. **Image-based lighting.**
  - Concepts: loading HDR equirectangular maps (stb_image HDR), converting them to a cubemap in compute, irradiance
    (cosine convolution or SH9), prefiltered specular mips with GGX importance sampling, the split-sum BRDF LUT,
    skybox, and wiring all of it into the deferred lighting pass.
  - Exercise: DamagedHelmet under several Poly Haven HDRIs.
  - Done when it visually matches the Khronos Sample Viewer.
- [ ] 37. **Ray tracing I: acceleration structures and ray queries.**
  - Concepts: BLAS/TLAS builds, scratch buffers, compaction, update vs rebuild, `VK_KHR_ray_query` in the lighting
    pass, a fallback when the GPU lacks support.
  - Exercise: ray-traced shadows and ambient occlusion in the deferred renderer.
  - Done when shadows are pixel-exact against the shadow-map-free reference.
- [ ] 38. **Ray tracing II: ray tracing pipeline and a path tracer.**
  - Concepts: the RT pipeline, shader groups, shader binding table alignment, closest-hit/miss/any-hit (alpha
    masks), progressive accumulation, IBL as the environment.
  - Exercise: a reference path tracer.
  - Done when it converges and you have compared it against the rasterized IBL result.
- [ ] 39. **A viewer for the splitter.**
  - Concepts: showing a `Scene` with color labels, updating label SSBOs without re-uploading geometry, an exploded
    view of the parts, a plate preview from `manifest.json`, picking (ray query or CPU BVH).
  - Exercise: a viewer mode for `Mfa3dSplitter` output.
  - This is the foundation for lesson 26's strokes.

## Roadmap

### Context

Goal: take a colored mesh, work out its color regions, split the **solid** into closed, independently printable
parts (one or more per color), and lay out the parts of each color on their own plate(s), so a single-material
printer can print each color and the user assembles the parts.

- Must be **general purpose**, not tied to Bambu Lab. Step 1 is a CLI. Step 2 (later) is a UI built on the user's own
  engine, so all logic lives in a reusable engine library and the CLI stays thin.
- Decisions so far: read standard 3MF colors **and** slicer paint; write **one plain 3MF per color**
  (`red_1.3mf`, `red_2.3mf` on overflow); keep the original outer surface **exact** via Manifold booleans; **C++20**.
  The existing C prototype is ported to C++.
- The attached paper (Zhang et al., *Constrained Random Walks*) is used to automatically refine the color-region
  boundaries on the surface, with seeds taken from the colors. Its multi-class extension (§6) is used, and the
  soft-constraint term (eq. 3–4) keeps boundaries near where they were painted. Its API also accepts
  foreground/background/soft/hard constraints from a caller, which is what the later UI needs.

### What exists today
- [executables/cli/bambu_paint.c](executables/cli/bambu_paint.c): reads `paint_color` subdivision trees with libzip
  and Expat, takes the palette from `filament_colour`, handles build-item/component transforms and units. It handles
  only one build item with a single mesh.
- [executables/cli/color_slices.c](executables/cli/color_slices.c): voxelizer (3-axis ray-parity inside test, paint
  seeds at surface crossings), exact 3-pass EDT that carries the nearest-seed label (`distance_line`, `assign_slots`),
  and NRRD/SVG debug output. Setting `depth = ∞` already gives the full-solid nearest-color partition.
- [executables/cli/main.cpp](executables/cli/main.cpp): lib3mf C++ color-group/base-material reading
  (`getTriangleColorProperties`). It has a bug: `allTriangles.emplace_back()` never copies the indices, so it will be
  replaced.
- Sample `assets/20261124211332_8c948214.3mf`: 976K vertices, 1.95M triangles, 61×43×84 mm, 4 filaments, almost all
  triangles painted. The mesh is **not clean**: 3 shells (the main one plus 54- and 8-triangle debris),
  4 duplicate triangles, 6 boundary edges and 4 non-manifold edges. A repair step is required before booleans.

### Architecture

```
engine/                      static lib "MfaSplitterEngine" (no printing to stdout, Bedrock logging, progress callback)
  core/   Mesh.hpp/.cpp          IndexedMesh {positions (mm, world), triangles}, adjacency, normals, areas
          Scene.hpp              meshes + per-triangle color samples + object names
          Color.hpp/.cpp         RGB↔CIELAB, ΔE2000
          SparseSolver.hpp/.cpp  CSR matrix + Jacobi-preconditioned CG (no Eigen)
  io/     ThreeMfReader.cpp      lib3mf C++: all build items, component transforms, unit→mm, color groups,
                                 base materials, per-corner colors (texture2d groups: later milestone)
          SlicerPaintReader.cpp  port of bambu_paint.c; reads paint_color (Bambu/Orca) and
                                 slic3rpe:mmu_segmentation (Prusa), palette from filament_colour / extruder_colour;
                                 detected by archive contents, not vendor
          ThreeMfWriter.cpp      plate files + assembly file (object-level color group)
          DebugWriters.cpp       slices.svg + volume.nrrd (ported from color_slices.c)
  stages/ Palette.cpp            group exact colors, merge within ΔE, optional k-means in Lab to N colors, --palette
          LabelRefinement.cpp    constrained random walks (paper)
          MeshRepair.cpp         dedupe triangles, drop debris shells, MeshGL::Merge, union overlapping shells
          VoxelPartition.cpp     port of voxelize/EDT; full partition or shell+core; label cleanup
          PartExtraction.cpp     per-label cutters (Manifold::LevelSet) + sequential booleans
          PartCleanup.cpp        Decompose, merge/drop slivers below min volume
          Orientation.cpp        choose print orientation per part
          PlateLayout.cpp        MaxRects packing per color into bed-sized plates
  Pipeline.hpp/.cpp              SplitOptions → SplitResult; runs the stages; progress + cancel hooks for the UI
executables/cli/main.cpp         argument parsing → Pipeline → writers
tests/                           ctest executables using synthetic meshes (no new framework)
```

The C files are ported to C++ with their algorithms unchanged (same decoder, same EDT), then removed from
`executables/cli`. `bambu_paint.h` and `color_slices.h` go too.

### Pipeline stages

1. **Read** → `Scene`. Flatten every build item, apply component and build transforms, scale to mm. Each triangle gets a
   color sample: an RGB value, or a list of (sub-triangle, RGB) pairs for slicer paint trees. Triangles without color
   take the object default, or a `--default-color`.
2. **Palette**. Collect colors weighted by area, group identical ones, and merge colors within `--merge-delta-e`
   (default 6). If the count is still above `--colors N`, run k-means in Lab. `--palette #rrggbb,...` snaps to the given
   filaments. Each triangle gets a label and a confidence (Lab distance to its cluster). Paint-tree triangles get the
   label with the largest sub-triangle area for refinement, while the voxel seeding still samples the tree (step 5).
3. **Label refinement (paper)**, on by default, `--no-refine` turns it off.
   - Graph = mesh vertices and edges, built on a copy normalized so the bounding-box diagonal is 1.
   - Edge distance follows eq. 5: `d = w1|vi−vj| + w2|ni−nj| + w3 f(κ)`. f follows eq. 6 (5× negative curvature);
     κ is the normal curvature along the edge (Meyer et al.). The w's are normalized so avg terms are 1:10:100 and
     avg d = 1. Weight `w = exp(−d²)`.
   - Seeds: vertices whose k-ring (k = `--refine-band`, default 3) carries one confident label. Unknowns: the
     boundary band plus low-confidence vertices. Soft constraint (λ = 3dᵢ, eq. 4) on the original boundary vertices.
   - Multi-label (§6): solve K−1 systems `L P_k = C_k` restricted to the unknowns with PCG, then take argmax per vertex.
     Triangle label = majority of its vertex labels. Then remove islands below `--min-region-area`.
   - The public API takes optional user constraints (seed / soft / hard vertex sets per label) for the future UI.
     Paper §3 contour optimization is a later milestone.
4. **Repair**. Remove duplicate and degenerate triangles, drop shells below `--min-shell-volume` (or below 0.1 % of the
   largest), then `MeshGL::Merge()`. Import each shell as a `Manifold`; if a shell is still not manifold, report it and
   use the voxel surface for that shell. Union the shells (`BatchBoolean Add`) so overlaps resolve.
5. **Voxel partition**, ported from `voxelize` and `assign_slots`.
   - Seeds come from the refined triangle labels (or raw paint-tree samples with `--no-refine`).
   - `--shell-depth` (default ∞) gives a full-solid nearest-color partition. A finite depth gives colored shells plus a
     core in `--core-color`.
   - Labels are kept for **all** voxels: inside from the partition, outside from the nearest seed, so each cutter
     reaches past the outer surface.
   - Clean up with a majority filter and by merging label components under `--min-part-volume` into the neighbor they
     share the most face contact with.
   - Grid padding becomes 2 voxels, and the resolution cap rises from 256 to 512 (memory is checked and the cap
     lowered if it would not fit).
6. **Part extraction**.
   - For each label, build a signed field φ_k from EDT(label k) − EDT(other labels), using the existing
     `distance_line` code, and sample it trilinearly.
   - Cutter: `Manifold::LevelSet(φ_k, paddedBox, pitch)`.
   - Sequential, so the parts tile the solid exactly: `remaining = solid`, then for each label (smallest first)
     `part_k = remaining ^ cutter_k` and `remaining -= cutter_k`; the last label gets `remaining`.
   - Decompose each part into connected pieces. Pieces below `--min-part-volume` are unioned into the touching part
     with the closest bounding box, or dropped with a warning.
7. **Orientation** (`--no-orient` disables it). Candidates: ±X, ±Y, ±Z plus the normals of the largest coplanar
   clusters, mainly the larger cut faces. Score = overhang area (faces steeper than `--overhang-angle` 45°, excluding
   faces on the bed) + λ·height. Rotate the best candidate and drop the part to z = 0.
8. **Layout**. Per color, pack XY footprints (0°/90°) with MaxRects into `--bed WxD` (default 256×256) using
   `--spacing` (default 5 mm). Overflow opens a new plate. Parts taller than `--bed-height` or wider than the bed are
   flagged.
9. **Write** (`--output`, default `build/split`):
   - `<color>_<n>.3mf` per plate. Objects carry the color as an object-level color group and are named
     `<color>_part<i>`.
   - `assembly.3mf`: all parts in their original positions, colored, for checking.
   - `manifest.json`: parts, color, volume, plate, transform. Useful to the UI later.
   - Optional `--debug-dir`: slices.svg, volume.nrrd, and the refined surface labels as a colored 3MF.

### CLI
```
Mfa3dSplitter <input.3mf> [--output dir] [--colors N | --palette #hex,...] [--merge-delta-e 6]
              [--no-refine] [--refine-band 3] [--resolution 256] [--shell-depth mm] [--core-color #hex]
              [--min-part-volume mm3] [--bed 256x256] [--bed-height 250] [--spacing 5]
              [--no-orient] [--debug-dir dir]
```
With no arguments it runs the sample asset, as now.

### Dependencies / build

- Add `submodules/manifold` (elalish/manifold, Apache-2.0, pinned to the latest v3.x tag). Turn off its tests,
  Python bindings and cross-section (Clipper2) features, and leave parallel/TBB off at first. Check the option names
  at the pinned tag.
- Reuse lib3mf (read and write), libzip and Expat as they are. No Eigen: `SparseSolver` is about 150 lines.
- New `engine/CMakeLists.txt`, wired into [CMakeLists.txt](CMakeLists.txt). [executables/cli/CMakeLists.txt](executables/cli/CMakeLists.txt)
  links only the engine. Add `enable_testing()` and `tests/`.

### Milestones (each one builds and runs end to end)

1. **Step 1: reliable extraction.** Engine library skeleton, ThreeMfReader (multi-object, transforms, units, color
   groups, base materials), SlicerPaintReader (port of `bambu_paint.c`, plus the Prusa attribute), works on
   Windows/Linux/macOS including non-ASCII paths. Debug output: the extracted mesh re-written as a colored 3MF.
2. **Step 2: reliable cutting.** MeshRepair, Manifold import, cutting a closed mesh with a cutter solid (sequential
   booleans), checked by volume sums.
3. **Palette + partition.** Palette stage, port of the voxelizer, full partition, per-label cutters, `assembly.3mf`.
4. **Printable output.** Cleanup, orientation, MaxRects plates, per-color 3MF files, manifest.
5. **Paper refinement.** Constrained random walks, with the constraint API for the UI.
6. **Later.** Texture colors (texture2d + stb_image), OBJ/PLY vertex-color readers, paper §3 contour optimization,
   alignment pins/clearance offset at interfaces, UI integration. Further out: automatic coloring with a learned model
   (see "Future work" below).

### Verification

- `tests/` (ctest), using synthetic meshes:
  - The paint decoder round-trips known codes.
  - Two-color cube: 2 parts whose volumes sum to the cube volume within 1e-6 relative, and both are manifold.
  - Sphere with a painted cap and a jagged boundary: refinement leaves a smooth boundary, measured as boundary length
    against the jagged input.
  - Palette merges near-identical colors.
  - MaxRects never overlaps parts and respects spacing.
- Sample asset: `cmake --build build && .\build\executables\cli\Mfa3dSplitter.exe`.
  - Expect 4 colors and the debris shells reported as dropped.
  - Every part must be manifold, and the sum of part volumes must be within 0.1 % of the repaired solid's volume
    (printed in the summary).
  - Note the runtime (target: under a minute at resolution 256).
- Manual: open `assembly.3mf` and a few `<color>_n.3mf` files in PrusaSlicer/Orca/Bambu Studio. Parts should sit flat,
  stay inside the bed, and slice without errors.

### Renderer (Part G, optional)

```
renderer/                 static lib "MfaRenderer" (vk::raii, Vulkan 1.3, SDL3, VMA)
  core/      Context, Device, Swapchain, FrameContext, Debug
  resources/ Buffer, Image, Sampler, Texture, DescriptorSchema, ShaderModule, Pipeline
  scene/     Camera (Arcball/Observer), GltfImporter, MeshAsset, Material, Lights, Environment (IBL)
  passes/    ForwardPass, GBufferPass, LightingPass, SkyboxPass, ImGuiPass, RayTracing (AS, RT pipeline)
  shaders/   GLSL compiled to SPIR-V at build time
executables/viewer/       glTF viewer + splitter-output viewer
bedrock/                  merged with V2's Math, Path, File, Signal, Memory/Blob, Deffer
```

- Dependencies (new submodules):
  - SDL3, Dear ImGui (SDL3 + Vulkan backends), glm, tinygltf (current version), stb, VulkanMemoryAllocator.
  - Vulkan-Headers (for `vulkan_raii.hpp`) and Vulkan-Loader.
  - The Vulkan SDK provides glslc and the validation layers.
- Not ported:
  - `VkRenderPass` and framebuffers (replaced by dynamic rendering)
  - runtime glslc (replaced by build-time compilation)
  - `VkDebugReportCallbackEXT` (replaced by debug utils)
  - the hand-written `*Group` lifetime structs (replaced by RAII members)
- Part G only depends on Part A, and only through the `Scene` type used in lessons 31 and 39. The
  `ShapeGenerator` fallback keeps Part G independent.

### Future work: automatic coloring with a learned model

The idea: train a model that suggests a color for each part of an uncolored mesh, for example a hat, a beard and a
body on a gnome. That way, a plain STL can go through the splitter without anyone painting it first.

- **It slots into the existing pipeline.** The model's output is the same thing the readers produce: one color label
  per triangle. Everything after that stays the same: palette, constrained-random-walk refinement, partition, plates.
  The CRW stage (Part C) is a natural cleanup step for noisy network predictions. Feed it the predicted labels as soft
  constraints, weighted by the model's confidence.
- **Possible approaches:**
  - *Direct mesh segmentation.* A network that works on the surface itself, such as DiffusionNet (Sharp et al. 2022)
    or MeshCNN (Hanocka et al. 2019), predicts a label per face. It is simple to wire in, but it needs labeled 3D data.
  - *Multi-view 2D.* Render the mesh from many views with the Part G renderer, segment or colorize each image with a 2D
    model, then project the results back onto the triangles and fuse them across views. Lesson 39's picking does the
    triangle lookup. This reuses strong pretrained image models, so it needs little 3D training data.
  - *Prompted coloring.* As above, but steered by a text prompt ("red hat, white beard"). Quantize the result to the
    loaded filaments with the Palette stage.
- **Training data.** The paint readers from Part A already turn painted 3MF projects into (mesh, per-triangle label)
  pairs, so a folder of painted models becomes a dataset. Check each model's license before training on downloaded
  ones. Synthetic data also works: color primitives or segmented datasets procedurally.
- **Labels vs colors.** Predict *regions*, not exact RGB, then let the user or the palette assign filaments. Region
  boundaries generalize across models better than color choices do.
- **Prerequisites.** Parts A–D, so that labels flow end to end; Part G for the multi-view route. If you pursue it, it
  can become its own optional part of the curriculum (data pipeline, model choice, training, evaluation by IoU
  against hand-painted models, integration as an engine stage).
